/*
===========================================================================
Copyright (C) 2024 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
// playerbot_movement.cpp: Manages bot movements

#include "playerbot.h"
#include "debuglines.h"
#include "pa_invasion.h"

static int maxFallHeight = 400;

// Pacific Assault maps ship a .wld companion (placement/terrain) that AA
// maps do not.  The Recast navmesh is built from BSP geometry, so on PA
// maps it does not cover the .ter terrain bots actually walk on and
// FindPath returns no nodes.  g_pa_bot_steer (default on) falls back to
// steering straight at the target over the terrain heightfield, with the
// existing blocked/temp-away logic unsticking the bot.  Bots themselves
// remain opt-in via sv_maxbots/sv_numbots (retail PA had none).
static bool PA_BotSteerActive()
{
    static str  cachedMap;
    static bool cachedPA = false;

    if (!g_pa_bot_steer || !g_pa_bot_steer->integer) {
        return false;
    }
    if (cachedMap != level.mapname) {
        char wldPath[MAX_QPATH];
        cachedMap = level.mapname;
        Com_sprintf(wldPath, sizeof(wldPath), "maps/%s.wld", level.mapname.c_str());
        cachedPA = gi.FS_ReadFile(wldPath, NULL, qtrue) != -1;
        if (cachedPA) {
            gi.Printf("PA_Bot: direct steering enabled on %s (g_pa_bot_steer 1)\n", level.mapname.c_str());
        }
    }
    return cachedPA;
}

// ---- PA bot route graph (2026-12-18) ----
// Retail PA MP maps ship no bot nav (no bots in retail) and the
// Recast mesh does not cover .ter terrain, so bots steered in a
// straight line at their target and hung on buildings/hills.
// Build a basic route graph once per map from authored points --
// info_player_* spawns, info_pathnode/info_waypoint if present,
// invasion objective positions -- deduped, linked to near
// neighbours whose connecting segment is walkable (stepped ground
// traces: no big drop/rise, no wall at step height).  MoveTo then
// follows A* waypoints; close targets with a clear segment still
// steer direct (combat).  g_pa_bot_routes 0 = old straight line.
#define PA_ROUTE_MAX_NODES 1280
#define PA_ROUTE_MAX_EDGES 10
struct PARouteNode {
    Vector pos;
    int    nbr[PA_ROUTE_MAX_EDGES];
    float  cost[PA_ROUTE_MAX_EDGES];
    int    numNbr;
};
static PARouteNode pa_routeNodes[PA_ROUTE_MAX_NODES];
static int         pa_routeNumNodes;
static str         pa_routeMap;
static cvar_t     *g_pa_bot_routes;

static bool PA_RouteWalkable(const Vector& a, const Vector& b)
{
    // Sample the segment: ground must exist and not step more
    // than ~2x STEPSIZE between samples, and the player box at
    // step height must not hit a wall.
    const Vector mins(-16, -16, 0), maxs(16, 16, 72 - STEPSIZE);
    const float  dist  = sqrt((a - b).lengthXYSquared());
    const int    steps = Q_max(1, (int)(dist / 128.0f));
    float        prevZ = a.z;
    bool         havePrev = false;
    for (int s = 0; s <= steps; s++) {
        Vector p = a + (b - a) * ((float)s / (float)steps);
        trace_t g = G_Trace(p + Vector(0, 0, 64), vec_zero, vec_zero,
                            p - Vector(0, 0, 512), NULL,
                            MASK_PLAYERSOLID, true, "PA bot route ground");
        if (g.fraction >= 1.0f) {
            return false; // hole / off terrain
        }
        if (havePrev && fabs(g.endpos[2] - prevZ) > 96.0f) {
            return false; // cliff / wall face
        }
        prevZ    = g.endpos[2];
        havePrev = true;
        if (s < steps) {
            Vector q = a + (b - a) * ((float)(s + 1) / (float)steps);
            Vector from(p.x, p.y, prevZ + STEPSIZE);
            Vector to(q.x, q.y, prevZ + STEPSIZE);
            trace_t w = G_Trace(from, mins, maxs, to, NULL,
                                MASK_PLAYERSOLID, true, "PA bot route wall");
            if (w.fraction < 1.0f && w.plane.normal[2] < MIN_WALK_NORMAL) {
                return false;
            }
        }
    }
    return true;
}

static void PA_RouteAddNode(const Vector& pos, int& nSpawn, int& nPath, int kind)
{
    if (pa_routeNumNodes >= PA_ROUTE_MAX_NODES) return;
    for (int i = 0; i < pa_routeNumNodes; i++) {
        if ((pa_routeNodes[i].pos - pos).lengthXYSquared() < Square(256)
            && fabs(pa_routeNodes[i].pos.z - pos.z) < 128) {
            return;
        }
    }
    PARouteNode& n = pa_routeNodes[pa_routeNumNodes++];
    n.pos    = pos;
    n.numNbr = 0;
    if (kind == 0) nSpawn++; else nPath++;
}

static void PA_RouteBuild(void)
{
    if (pa_routeMap == level.mapname) return;
    pa_routeMap      = level.mapname;
    pa_routeNumNodes = 0;
    int nSpawn = 0, nPath = 0, nObj = 0, nEdges = 0, nComponents = 0;
    {
        for (int i = 0; i < 16; i++) {
            float ox, oy;
            if (!PA_Invasion_ObjectivePos(i, &ox, &oy)) continue;
            // Objective XY only: ground-snap z by trace.
            Vector top(ox, oy, 8192);
            trace_t g = G_Trace(top, vec_zero, vec_zero,
                                Vector(ox, oy, -8192), NULL,
                                MASK_PLAYERSOLID, true, "PA bot route obj");
            if (g.fraction >= 1.0f) continue;
            int before = pa_routeNumNodes;
            PA_RouteAddNode(Vector(ox, oy, g.endpos[2]), nSpawn, nPath, 1);
            if (pa_routeNumNodes > before) nObj++;
        }
    }
    for (int i = 1; i <= level.m_SimpleArchivedEntities.NumObjects(); i++) {
        SimpleArchivedEntity *ent = level.m_SimpleArchivedEntities.ObjectAt(i);
        const char *cn = ent->getClassID();
        if (!Q_stricmp(cn, "info_player_deathmatch")
            || !Q_stricmp(cn, "info_player_allied")
            || !Q_stricmp(cn, "info_player_axis")) {
            PA_RouteAddNode(ent->origin, nSpawn, nPath, 0);
        } else if (!Q_stricmp(cn, "info_pathnode")
                   || !Q_stricmp(cn, "info_waypoint")
                   || !Q_stricmp(cn, "info_patharea")) {
            PA_RouteAddNode(ent->origin, nSpawn, nPath, 1);
        }
    }
    // Link each node to its nearest neighbours (walkable only).
    for (int i = 0; i < pa_routeNumNodes; i++) {
        int   cand[PA_ROUTE_MAX_NODES];
        float candD[PA_ROUTE_MAX_NODES];
        int   nc = 0;
        for (int j = 0; j < pa_routeNumNodes; j++) {
            if (j == i) continue;
            float d = sqrt((pa_routeNodes[j].pos - pa_routeNodes[i].pos).lengthXYSquared());
            if (d < 64 || d > 1800) continue;
            cand[nc] = j; candD[nc] = d; nc++;
        }
        // partial selection of nearest 16 candidates to test
        for (int k = 0; k < nc && k < 16; k++) {
            int best = k;
            for (int m = k + 1; m < nc; m++) if (candD[m] < candD[best]) best = m;
            int ti = cand[k]; cand[k] = cand[best]; cand[best] = ti;
            float tf = candD[k]; candD[k] = candD[best]; candD[best] = tf;
        }
        for (int k = 0; k < nc && k < 16
             && pa_routeNodes[i].numNbr < PA_ROUTE_MAX_EDGES; k++) {
            int j = cand[k];
            bool dup = false;
            for (int e = 0; e < pa_routeNodes[i].numNbr; e++)
                if (pa_routeNodes[i].nbr[e] == j) dup = true;
            if (dup) continue;
            if (!PA_RouteWalkable(pa_routeNodes[i].pos, pa_routeNodes[j].pos)) continue;
            PARouteNode& n = pa_routeNodes[i];
            n.nbr[n.numNbr]  = j;
            n.cost[n.numNbr] = candD[k];
            n.numNbr++;
            nEdges++;
            // undirected: add reverse if room
            PARouteNode& r = pa_routeNodes[j];
            bool rdup = false;
            for (int e = 0; e < r.numNbr; e++) if (r.nbr[e] == i) rdup = true;
            if (!rdup && r.numNbr < PA_ROUTE_MAX_EDGES) {
                r.nbr[r.numNbr] = i; r.cost[r.numNbr] = candD[k]; r.numNbr++;
            }
        }
    }
    // Second pass: low-degree nodes (interior/staged spawns the
    // 1800u pass left isolated -- Corregidor/Airfield had 80+
    // components) try farther neighbours, same walkable gate.
    for (int i = 0; i < pa_routeNumNodes; i++) {
        if (pa_routeNodes[i].numNbr >= 2) continue;
        int   cand[PA_ROUTE_MAX_NODES];
        float candD[PA_ROUTE_MAX_NODES];
        int   nc = 0;
        for (int j = 0; j < pa_routeNumNodes; j++) {
            if (j == i) continue;
            float d = sqrt((pa_routeNodes[j].pos - pa_routeNodes[i].pos).lengthXYSquared());
            if (d < 64 || d > 3200) continue;
            cand[nc] = j; candD[nc] = d; nc++;
        }
        for (int k = 0; k < nc && k < 24; k++) {
            int best = k;
            for (int m = k + 1; m < nc; m++) if (candD[m] < candD[best]) best = m;
            int ti = cand[k]; cand[k] = cand[best]; cand[best] = ti;
            float tf = candD[k]; candD[k] = candD[best]; candD[best] = tf;
        }
        for (int k = 0; k < nc && k < 24
             && pa_routeNodes[i].numNbr < PA_ROUTE_MAX_EDGES; k++) {
            int j = cand[k];
            bool dup = false;
            for (int e = 0; e < pa_routeNodes[i].numNbr; e++)
                if (pa_routeNodes[i].nbr[e] == j) dup = true;
            if (dup) continue;
            if (!PA_RouteWalkable(pa_routeNodes[i].pos, pa_routeNodes[j].pos)) continue;
            PARouteNode& n = pa_routeNodes[i];
            n.nbr[n.numNbr] = j; n.cost[n.numNbr] = candD[k]; n.numNbr++;
            nEdges++;
            PARouteNode& r = pa_routeNodes[j];
            bool rdup = false;
            for (int e = 0; e < r.numNbr; e++) if (r.nbr[e] == i) rdup = true;
            if (!rdup && r.numNbr < PA_ROUTE_MAX_EDGES) {
                r.nbr[r.numNbr] = i; r.cost[r.numNbr] = candD[k]; r.numNbr++;
            }
            if (n.numNbr >= 3) break;
        }
    }
    // component count (diagnostic: isolated nodes get no routes)
    {
        static int seen[PA_ROUTE_MAX_NODES];
        memset(seen, 0, sizeof(seen));
        for (int i = 0; i < pa_routeNumNodes; i++) {
            if (seen[i]) continue;
            nComponents++;
            int stack[PA_ROUTE_MAX_NODES], sp = 0;
            stack[sp++] = i; seen[i] = 1;
            while (sp) {
                int cur = stack[--sp];
                for (int e = 0; e < pa_routeNodes[cur].numNbr; e++) {
                    int nb = pa_routeNodes[cur].nbr[e];
                    if (!seen[nb]) { seen[nb] = 1; stack[sp++] = nb; }
                }
            }
        }
    }
    gi.Printf("PA_BotRoute: %s nodes=%i (spawn=%i path=%i obj=%i) edges=%i components=%i\n",
              level.mapname.c_str(), pa_routeNumNodes, nSpawn, nPath, nObj,
              nEdges, nComponents);
}

// A* from nearest node to `from` to nearest node to `to`.
// Fills out[] with waypoint positions (excluding start node,
// including goal node); returns count, 0 = no route.
static int PA_RouteFind(const Vector& from, const Vector& to, Vector *out, int maxOut)
{
    PA_RouteBuild();
    if (pa_routeNumNodes < 2) return 0;
    int start = -1, goal = -1;
    float bestS = 1e30f, bestG = 1e30f;
    for (int i = 0; i < pa_routeNumNodes; i++) {
        float ds = (pa_routeNodes[i].pos - from).lengthXYSquared();
        float dg = (pa_routeNodes[i].pos - to).lengthXYSquared();
        if (ds < bestS) { bestS = ds; start = i; }
        if (dg < bestG) { bestG = dg; goal = i; }
    }
    if (start < 0 || goal < 0 || start == goal) return 0;
    if (bestS > Square(2400) || bestG > Square(2400)) return 0;
    static float gScore[PA_ROUTE_MAX_NODES];
    static int   came[PA_ROUTE_MAX_NODES];
    static byte  closed[PA_ROUTE_MAX_NODES];
    for (int i = 0; i < pa_routeNumNodes; i++) {
        gScore[i] = 1e30f; came[i] = -1; closed[i] = 0;
    }
    gScore[start] = 0;
    for (;;) {
        int cur = -1; float bestF = 1e30f;
        for (int i = 0; i < pa_routeNumNodes; i++) {
            if (closed[i] || gScore[i] >= 1e29f) continue;
            float f = gScore[i]
                + sqrt((pa_routeNodes[i].pos - pa_routeNodes[goal].pos).lengthXYSquared());
            if (f < bestF) { bestF = f; cur = i; }
        }
        if (cur < 0) return 0;
        if (cur == goal) break;
        closed[cur] = 1;
        for (int e = 0; e < pa_routeNodes[cur].numNbr; e++) {
            int nb = pa_routeNodes[cur].nbr[e];
            float ng = gScore[cur] + pa_routeNodes[cur].cost[e];
            if (ng < gScore[nb]) { gScore[nb] = ng; came[nb] = cur; }
        }
    }
    int rev[PA_ROUTE_MAX_NODES], n = 0;
    for (int cur = goal; cur >= 0 && cur != start; cur = came[cur]) {
        rev[n++] = cur;
        if (n >= PA_ROUTE_MAX_NODES) break;
    }
    int count = 0;
    for (int i = n - 1; i >= 0 && count < maxOut; i--) {
        out[count++] = pa_routeNodes[rev[i]].pos;
    }
    return count;
}

BotMovement::BotMovement()
{
    controlledEntity = NULL;

    m_pPath         = NULL;
    m_iLastMoveTime = 0;

    m_bPathing       = false;
    m_bPADirect      = false;
    m_iPALastLog     = 0;
    m_vSmoothDir     = vec_zero;
    m_bSmoothDirValid = false;
    m_iRouteCount    = 0;
    m_iRouteIdx      = 0;
    m_iTempAwayState = 0;
    m_fAttractTime   = 0;

    m_iCheckPathTime = 0;
    m_iTempAwayTime  = 0;
    m_iNumBlocks     = 0;

    m_bAvoidCollision     = false;
    m_iCollisionCheckTime = 0;
}

BotMovement::~BotMovement()
{
    delete m_pPath;
}

void BotMovement::SetControlledEntity(Player *newEntity)
{
    controlledEntity = newEntity;
}

void BotMovement::MoveThink(usercmd_t& botcmd)
{
    Vector vAngles;
    Vector vWishDir;
    Vector vDelta;

    botcmd.forwardmove = 0;
    botcmd.rightmove   = 0;

    CheckAttractiveNodes();

    if (!IsMoving() || !m_pPath) {
        return;
    }

    if (m_pPath->GetNodeCount()) {
        m_vTargetPos = m_pPath->GetDestination();
    }

    if (m_pPath->IsQuerying()) {
        m_iLastMoveTime = level.inttime;
    }

    if (level.inttime >= m_iLastMoveTime + 5000 && m_vCurrentOrigin != controlledEntity->origin) {
        m_vCurrentOrigin = controlledEntity->origin;

        if (m_pPath->GetNodeCount() && !controlledEntity->GetLadder()) {
            // recalculate paths because of a new origin

            PathSearchParameter parameters;
            parameters.entity     = controlledEntity;
            parameters.fallHeight = maxFallHeight;
            m_pPath->FindPath(controlledEntity->origin, m_pPath->GetDestination(), parameters);
        }

        m_iLastMoveTime = level.inttime;
    }

    if (m_iTempAwayState == 2 && level.inttime >= m_iTempAwayTime + 750) {
        m_iTempAwayState = 0;

        if (!m_bPADirect) {
            PathSearchParameter parameters;
            parameters.entity     = controlledEntity;
            parameters.fallHeight = maxFallHeight;
            m_pPath->FindPath(controlledEntity->origin, m_vTargetPos, parameters);
        }
        // PA direct: m_vTargetPos is still the goal; steering
        // resumes at it after the sidestep, no path query.

        m_iLastMoveTime  = level.inttime;
        m_iCheckPathTime = level.inttime;
    }

    // PA route following: steer at the current waypoint, final
    // target only once the route is exhausted.  Advance on
    // proximity (generous: corners cut like a player would).
    while (m_bPADirect && m_iRouteIdx < m_iRouteCount
           && (m_vRoute[m_iRouteIdx] - controlledEntity->origin).lengthXYSquared()
                  <= Square(112)) {
        m_iRouteIdx++;
    }
    const Vector paSteer = (m_bPADirect && m_iRouteIdx < m_iRouteCount)
                               ? m_vRoute[m_iRouteIdx] : m_vTargetPos;
    vDelta = m_pPath->GetCurrentDelta();
    if (m_bPADirect && !m_pPath->GetNodeCount()) {
        vDelta = paSteer - controlledEntity->origin;
        if (level.inttime >= m_iPALastLog + 10000) {
            m_iPALastLog = level.inttime;
            gi.Printf(
                "PA_Bot: %s at (%.0f %.0f %.0f) -> target (%.0f %.0f %.0f) dist %.0f\n",
                controlledEntity->client ? controlledEntity->client->pers.netname : "?",
                controlledEntity->origin.x, controlledEntity->origin.y, controlledEntity->origin.z,
                paSteer.x, paSteer.y, paSteer.z,
                (float)sqrt((double)vDelta.lengthXYSquared())
            );
        }
    }
    vDelta = FixDeltaFromCollision(vDelta);

    if (m_pPath->GetNodeCount()) {
        m_pPath->UpdatePos(controlledEntity->origin);

        m_vCurrentGoal = controlledEntity->origin;
        VectorAdd2D(m_vCurrentGoal, vDelta, m_vCurrentGoal);

        if (MoveDone()) {
            // Clear the path
            m_pPath->Clear();
        }
    }

    if (ai_debugpath->integer) {
        G_DebugLine(controlledEntity->centroid, m_vCurrentGoal + Vector(0, 0, 36), 1, 1, 0, 1);
    }

    // Check if we're blocked
    if (level.inttime >= m_iCheckPathTime + 1000 && m_iTempAwayState != 2) {
        bool blocked = false;

        m_iCheckPathTime = level.inttime;

        if (m_iNumBlocks >= 5) {
            // Give up
            ClearMove();
        }

        if (!m_pPath->IsQuerying() && !controlledEntity->GetLadder()) {
            if (controlledEntity->GetMoveResult() >= MOVERESULT_BLOCKED
                || controlledEntity->velocity.lengthSquared() <= Square(8)) {
                blocked = true;
            } else if ((controlledEntity->origin - m_vLastCheckPos[0]).lengthSquared() <= Square(64)
                       && (controlledEntity->origin - m_vLastCheckPos[1]).lengthSquared() <= Square(64)) {
                blocked = true;
            }
        }

        if (!blocked) {
            m_iTempAwayState = 0;
            m_iNumBlocks     = 0;

            if (!m_pPath->GetNodeCount() && !m_bPADirect) {
                // No path: random-walk.  PA direct steering has no
                // nodes by design, and this used to replace its
                // real target with a random point every second.
                m_vTargetPos   = controlledEntity->origin + Vector(G_CRandom(512), G_CRandom(512), G_CRandom(512));
                m_vCurrentGoal = m_vTargetPos;
            }
        } else if (m_iTempAwayState == 0) {
            m_iLastBlockTime = level.inttime;
            m_iTempAwayState = 1;
        }

        if (m_iTempAwayState && level.inttime >= m_iLastBlockTime + 1000) {
            Vector delta;
            Vector dir;

            m_iTempAwayState = 2;
            m_iTempAwayTime  = level.inttime;
            m_iNumBlocks++;

            // Try to backward a little
            if (m_pPath->GetNodeCount()) {
                delta = m_pPath->GetCurrentDelta();
            } else {
                delta = paSteer - controlledEntity->origin;
            }
            // Repeatedly blocked on a route waypoint: skip it
            // rather than grind on the obstacle forever.
            if (m_bPADirect && m_iNumBlocks >= 1
                && m_iRouteIdx < m_iRouteCount) {
                m_iRouteIdx++;
            }

            m_pPath->Clear();

            if (m_bPADirect) {
                // Sidestep around whatever blocked us: probe both
                // sides at step height and take the clearer one.
                // (Generic path below set the goal to target+offset,
                // i.e. still straight through the obstacle.)
                Vector fwd = delta;
                fwd.z      = 0;
                fwd.normalize();
                const Vector side(-fwd.y, fwd.x, 0);
                const float  step = m_iNumBlocks < 2 ? 192.0f : 320.0f;
                Vector       mins = controlledEntity->mins;
                Vector       maxs = controlledEntity->maxs;
                maxs.z -= STEPSIZE;
                const Vector org = controlledEntity->origin + Vector(0, 0, STEPSIZE);
                trace_t      trR = G_Trace(org, mins, maxs, org + side * step,
                                           controlledEntity, MASK_PLAYERSOLID,
                                           true, "PA bot sidestep");
                trace_t      trL = G_Trace(org, mins, maxs, org - side * step,
                                           controlledEntity, MASK_PLAYERSOLID,
                                           true, "PA bot sidestep");
                const float  sign = trR.fraction >= trL.fraction ? 1.0f : -1.0f;
                m_vCurrentGoal    = controlledEntity->origin + side * (sign * step)
                                    + fwd * 64;
            } else if (m_iNumBlocks < 2) {
                dir   = -delta;
                dir.z = 0;
                dir.normalize();

                if (dir.x < -0.5 || dir.x > 0.5) {
                    dir.x *= 4;
                    dir.y /= 4;
                } else if (dir.y < -0.5 || dir.y > 0.5) {
                    dir.x /= 4;
                    dir.y *= 4;
                } else {
                    dir.x = G_CRandom(2);
                    dir.y = G_CRandom(2);
                }

                m_vCurrentGoal = controlledEntity->origin + delta + dir * 128;
            } else {
                m_vCurrentGoal = controlledEntity->origin + Vector(G_CRandom(512), G_CRandom(512), G_CRandom(512));
            }
        }

        m_vLastCheckPos[1] = m_vLastCheckPos[0];
        m_vLastCheckPos[0] = controlledEntity->origin;
    }

    if (ai_debugpath->integer) {
        int i;
        int nodecount = m_pPath->GetNodeCount();

        for (i = 0; i < nodecount - 1; i++) {
            PathNav      node1  = m_pPath->GetNode(i);
            PathNav      node2  = m_pPath->GetNode(i + 1);
            const Vector vStart = node1.origin + Vector(0, 0, 32);
            const Vector vEnd   = node2.origin + Vector(0, 0, 32);

            G_DebugLine(vStart, vEnd, 1, 0, 0, 1);
        }
    }

    if (m_bPADirect && !m_pPath->GetNodeCount()) {
        if (m_iTempAwayState == 0
            && (m_vTargetPos - controlledEntity->origin).lengthXYSquared() <= Square(64)) {
            ClearMove();
        } else if (m_iTempAwayState == 0) {
            m_vCurrentGoal = paSteer;
        }
    } else if (m_pPath->GetNodeCount() || m_iTempAwayState != 0) {
        if ((m_vTargetPos - controlledEntity->origin).lengthSquared() <= Square(16)) {
            ClearMove();
        }
    } else {
        //if ((m_vTargetPos - controlledEntity->origin).lengthXYSquared() <= Square(16)) {
        ClearMove();
        //}
    }

    // Rotate the dir
    if (m_pPath->GetNodeCount()) {
        m_vCurrentDir = CalculateDir(vDelta);
    } else {
        m_vCurrentDir = CalculateDir(m_vCurrentGoal - controlledEntity->origin);
    }

    if (m_bPADirect) {
        // Low-pass the wish direction: direct steering recomputed
        // it from scratch every frame, so collision-avoidance
        // waypoint flips snapped the bot's run direction (and
        // facing) instantly.  ~6/s still turns crisply.
        if (!m_bSmoothDirValid) {
            m_vSmoothDir      = m_vCurrentDir;
            m_bSmoothDirValid = true;
        } else {
            const float k = Q_min(1.0f, level.frametime * 6.0f);
            m_vSmoothDir += (m_vCurrentDir - m_vSmoothDir) * k;
            m_vSmoothDir.z = 0;
            if (m_vSmoothDir.lengthSquared() > 0.001f) {
                m_vSmoothDir.normalize();
                m_vCurrentDir = m_vSmoothDir;
            } else {
                m_vSmoothDir = m_vCurrentDir;
            }
        }
    }

    if (m_bPADirect && controlledEntity->velocity.z > -200) {
        // Edge/hole guard: PA terrain has heightfield holes bots
        // fell through dozens of times per match.  Probe the
        // ground ahead; if it drops away, deflect to the side
        // that still has ground instead of walking off.
        auto groundAt = [&](const Vector& dir, float ahead) {
            const Vector at = controlledEntity->origin + dir * ahead
                              + Vector(0, 0, STEPSIZE);
            trace_t tr = G_Trace(at, vec_zero, vec_zero,
                                 at - Vector(0, 0, STEPSIZE + 320),
                                 controlledEntity, MASK_PLAYERSOLID,
                                 true, "PA bot edge guard");
            return tr.fraction < 1.0f;
        };
        if (!groundAt(m_vCurrentDir, 56) || !groundAt(m_vCurrentDir, 112)) {
            const Vector side(-m_vCurrentDir.y, m_vCurrentDir.x, 0);
            if (groundAt(side, 72)) {
                m_vCurrentDir = side;
            } else if (groundAt(-side, 72)) {
                m_vCurrentDir = -side;
            } else {
                m_vCurrentDir = -m_vCurrentDir;
            }
            m_vSmoothDir = m_vCurrentDir;
        }
    }

    vWishDir = CalculateRelativeWishDirection(m_vCurrentDir);

    // Forward to the specified direction
    float x = vWishDir.x * 127;
    float y = -vWishDir.y * 127;

    botcmd.forwardmove = (signed char)Q_clamp(x, -127, 127);
    botcmd.rightmove   = (signed char)Q_clamp(y, -127, 127);
    botcmd.upmove      = 0;

    CheckJump(botcmd);

    if (!m_bJump) {
        CheckJumpOverEdge(botcmd);
    }
}

Vector BotMovement::CalculateDir(const Vector& delta) const
{
    Vector dir;

    dir    = delta;
    dir[2] = 0;
    VectorNormalize2D(dir);

    return dir;
}

Vector BotMovement::CalculateRelativeWishDirection(const Vector& dir) const
{
    Vector angles;
    Vector wishdir;

    angles = dir.toAngles() - controlledEntity->angles;
    angles.AngleVectorsLeft(&wishdir);

    return wishdir;
}

void BotMovement::CheckAttractiveNodes()
{
    for (int i = m_attractList.NumObjects(); i > 0; i--) {
        nodeAttract_t *a = m_attractList.ObjectAt(i);

        if (a->m_pNode == NULL || !a->m_pNode->CheckTeam(controlledEntity) || level.time > a->m_fRespawnTime) {
            delete a;
            m_attractList.RemoveObjectAt(i);
        }
    }
}

void BotMovement::CheckEndPos(Entity *entity)
{
    Vector  start;
    Vector  end;
    trace_t trace;

    if (!m_pPath->GetNodeCount()) {
        return;
    }

    start = m_pPath->GetDestination();
    end   = m_vTargetPos;

    trace =
        G_Trace(start, entity->mins, entity->maxs, end, entity, MASK_TARGETPATH, true, "BotController::CheckEndPos");

    if (trace.fraction < 0.95f) {
        m_vTargetPos = trace.endpos;
    }
}

void BotMovement::CheckJump(usercmd_t& botcmd)
{
    Vector  start;
    Vector  end;
    Vector  dir;
    Vector  delta;
    trace_t trace;

    if (controlledEntity->GetLadder()) {
        if (g_navigation_legacy->integer) {
            botcmd.upmove = botcmd.upmove ? 0 : 127;
        } else if (!m_pPath->GetNodeCount()) {
            // If the bot is not moving, cancel it
            botcmd.upmove = botcmd.upmove ? 0 : 127;
        }
        return;
    }

    if (!controlledEntity->groundentity && !controlledEntity->client->ps.walking) {
        // Falling
        m_bJump = false;
        return;
    }

    dir = m_vCurrentDir;

    start = controlledEntity->origin + Vector(0, 0, STEPSIZE);
    end =
        controlledEntity->origin + Vector(0, 0, STEPSIZE) + dir * (controlledEntity->maxs.y - controlledEntity->mins.y);

    if (ai_debugpath->integer) {
        G_DebugLine(start, end, 1, 0, 1, 1);
    }

    // Check if the bot needs to jump
    trace = G_Trace(
        start,
        controlledEntity->mins,
        controlledEntity->maxs,
        end,
        controlledEntity,
        MASK_PLAYERSOLID,
        false,
        "BotController::CheckJump"
    );

    // No need to jump.  A walkable slope (same MIN_WALK_NORMAL
    // limit pmove uses) rising into the step-height probe is
    // ground to walk up, not an obstacle to jump: on PA terrain
    // this probe hits every moderate uphill.
    if (!trace.startsolid
        && (trace.fraction > 0.5f
            || (trace.fraction < 1.0f && trace.plane.normal[2] >= MIN_WALK_NORMAL))) {
        m_bJump = false;
        return;
    }

    start = controlledEntity->origin;
    end   = controlledEntity->origin;
    end.z += STEPSIZE * 3;
    end.z += STEPSIZE / 1.5;

    if (ai_debugpath->integer) {
        G_DebugLine(start, end, 1, 0, 1, 1);
    }

    // Check if the bot can jump up
    trace = G_Trace(
        start,
        controlledEntity->mins,
        controlledEntity->maxs,
        end,
        controlledEntity,
        MASK_PLAYERSOLID,
        true,
        "BotController::CheckJump"
    );

    start = trace.endpos;
    end   = trace.endpos + dir * (controlledEntity->maxs.y - controlledEntity->mins.y);

    if (ai_debugpath->integer) {
        G_DebugLine(start, end, 1, 0, 1, 1);
    }

    Vector bounds[2];
    bounds[0] = Vector(controlledEntity->mins[0], controlledEntity->mins[1], 0);
    bounds[1] = Vector(
        controlledEntity->maxs[0],
        controlledEntity->maxs[1],
        (controlledEntity->maxs[0] + controlledEntity->maxs[1]) * 0.5
    );

    // Check if the bot can jump at the location
    trace = G_Trace(
        start, bounds[0], bounds[1], end, controlledEntity, MASK_PLAYERSOLID, false, "BotController::CheckJump"
    );

    if (trace.plane.normal[2] <= MIN_WALK_NORMAL && trace.fraction < 1) {
        m_bJump = false;
        return;
    }

    if (!m_bJump) {
        m_bJump          = true;
        m_iJumpCheckTime = level.inttime;
        m_vJumpLocation  = controlledEntity->origin;
    } else if (level.inttime > m_iJumpCheckTime + 100) {
        m_bJump = false;

        delta = m_vJumpLocation - controlledEntity->origin;
        if (delta.lengthSquared() < Square(32)) {
            botcmd.upmove = 127;
        }
    }
}

void BotMovement::CheckJumpOverEdge(usercmd_t& botcmd)
{
    Vector  start;
    Vector  end;
    Vector  dir;
    trace_t trace;

    if (!controlledEntity->groundentity && !controlledEntity->client->ps.walking) {
        // Falling
        return;
    }

    dir = m_vCurrentDir;

    start = controlledEntity->origin + Vector(0, 0, STEPSIZE);
    end =
        controlledEntity->origin + Vector(0, 0, STEPSIZE) + dir * (controlledEntity->maxs.y - controlledEntity->mins.y);

    if (ai_debugpath->integer) {
        G_DebugLine(start, end, 1, 0, 1, 1);
    }

    // Check if the bot needs to jump
    trace = G_Trace(
        start,
        controlledEntity->mins,
        controlledEntity->maxs,
        end,
        controlledEntity,
        MASK_PLAYERSOLID,
        false,
        "BotController::CheckJumpOverEdge"
    );

    if (trace.fraction < 1) {
        // Blocked
        return;
    }

    //
    // Check if falling
    //

    start = trace.endpos;
    end   = start - Vector(0, 0, STEPSIZE * 2);

    trace = G_Trace(
        start,
        controlledEntity->mins,
        controlledEntity->maxs,
        end,
        controlledEntity,
        MASK_PLAYERSOLID,
        false,
        "BotController::CheckJumpOverEdge"
    );

    if (trace.fraction != 1.0) {
        // Blocked
        return;
    }

    //
    // Check if there is an edge at the end
    //

    end = start + dir * controlledEntity->GetRunSpeed() / 2.0;
    end -= Vector(0, 0, STEPSIZE * 2);

    trace = G_Trace(
        start,
        controlledEntity->mins,
        controlledEntity->maxs,
        end,
        controlledEntity,
        MASK_PLAYERSOLID,
        false,
        "BotController::CheckJumpOverEdge"
    );

    if (trace.fraction == 1) {
        return;
    }

    if (!botcmd.upmove) {
        botcmd.upmove = 127;
    } else {
        botcmd.upmove = 0;
    }
}

/*
====================
AvoidPath

Avoid the specified position within the radius and start from a direction
====================
*/
void BotMovement::AvoidPath(
    Vector vAvoid, float fAvoidRadius, Vector vPreferredDir, float *vLeashHome, float fLeashRadius
)
{
    Vector vDir;

    if (vPreferredDir == vec_zero) {
        vDir = controlledEntity->origin - vAvoid;
        VectorNormalizeFast(vDir);
    } else {
        vDir = vPreferredDir;
    }

    PathSearchParameter parameters;
    parameters.entity     = controlledEntity;
    parameters.fallHeight = maxFallHeight;
    parameters.leashDist  = fLeashRadius;
    if (vLeashHome) {
        parameters.leashHome = vLeashHome;
    }

    if (!m_pPath) {
        m_pPath = IPather::CreatePather();
    }

    if (PA_BotSteerActive()) {
        // No navmesh query on PA (see MoveTo): steer away directly.
        m_pPath->Clear();
        NewMove();
        Vector dir = vDir;
        dir.z      = 0;
        dir.normalize();
        m_bPADirect     = true;
        m_iRouteCount   = 0;
        m_iRouteIdx     = 0;
        m_vTargetPos    = controlledEntity->origin + dir * Q_min(fAvoidRadius, 2048.0f);
        m_vCurrentGoal  = m_vTargetPos;
        m_iLastMoveTime = level.inttime;
        return;
    }

    m_pPath->FindPathAway(controlledEntity->origin, vAvoid, vDir, fAvoidRadius, parameters);

    NewMove();

    if (!m_pPath->GetNodeCount()) {
        if (PA_BotSteerActive()) {
            Vector dir = vDir;
            dir.z      = 0;
            dir.normalize();
            m_bPADirect     = true;
            m_iRouteCount   = 0;
            m_iRouteIdx     = 0;
            m_vTargetPos   = controlledEntity->origin + dir * Q_min(fAvoidRadius, 2048.0f);
            m_vCurrentGoal = m_vTargetPos;
            m_iLastMoveTime = level.inttime;
            return;
        }
        // Random movements
        m_vTargetPos = controlledEntity->origin + Vector(G_Random(256) - 128, G_Random(256) - 128, G_Random(256) - 128);
        m_vCurrentGoal = m_vTargetPos;
        return;
    }
    m_bPADirect = false;

    m_iLastMoveTime = level.inttime;
    m_vTargetPos    = m_pPath->GetDestination();
}

/*
====================
MoveNear

Move near the specified position within the radius
====================
*/
void BotMovement::MoveNear(Vector vNear, float fRadius, float *vLeashHome, float fLeashRadius)
{
    PathSearchParameter parameters;
    parameters.entity     = controlledEntity;
    parameters.fallHeight = maxFallHeight;
    parameters.leashDist  = fLeashRadius;
    if (vLeashHome) {
        parameters.leashHome = vLeashHome;
    }

    if (!m_pPath) {
        m_pPath = IPather::CreatePather();
    }

    if (PA_BotSteerActive()) {
        m_pPath->Clear();
        NewMove();
        m_bPADirect     = true;
        m_iRouteCount   = 0;
        m_iRouteIdx     = 0;
        m_vTargetPos    = vNear;
        m_vCurrentGoal  = vNear;
        m_iLastMoveTime = level.inttime;
        return;
    }

    m_pPath->FindPathNear(controlledEntity->origin, vNear, fRadius, parameters);
    NewMove();

    if (!m_pPath->GetNodeCount()) {
        if (PA_BotSteerActive()) {
            m_bPADirect     = true;
            m_iRouteCount   = 0;
            m_iRouteIdx     = 0;
            m_vTargetPos    = vNear;
            m_vCurrentGoal  = vNear;
            m_iLastMoveTime = level.inttime;
            return;
        }
        m_bPathing = false;
        return;
    }
    m_bPADirect = false;

    m_iLastMoveTime = level.inttime;
    m_vTargetPos    = m_pPath->GetDestination();
}

/*
====================
MoveTo

Move to the specified position
====================
*/
void BotMovement::MoveTo(Vector vPos, float *vLeashHome, float fLeashRadius)
{
    m_vTargetPos = vPos;

    PathSearchParameter parameters;
    parameters.entity     = controlledEntity;
    parameters.fallHeight = maxFallHeight;
    parameters.leashDist  = fLeashRadius;
    if (vLeashHome) {
        parameters.leashHome = vLeashHome;
    }

    if (!m_pPath) {
        m_pPath = IPather::CreatePather();
    }

    if (PA_BotSteerActive()) {
        // Skip the Recast query entirely: it does not cover PA terrain
        // and is expensive on invasion-sized navmeshes.
        if (!m_pPath) {
            m_pPath = IPather::CreatePather();
        }
        m_pPath->Clear();
        NewMove();
        m_bPADirect     = true;
        m_vCurrentGoal  = m_vTargetPos;
        m_iLastMoveTime = level.inttime;
        m_iRouteCount   = 0;
        m_iRouteIdx     = 0;
        if (!g_pa_bot_routes) {
            g_pa_bot_routes = gi.Cvar_Get("g_pa_bot_routes", "1", 0);
        }
        if (g_pa_bot_routes->integer) {
            const float distSq = (vPos - controlledEntity->origin).lengthXYSquared();
            // Close + walkable segment: steer direct (combat).
            if (distSq > Square(768)
                || !PA_RouteWalkable(controlledEntity->origin, vPos)) {
                m_iRouteCount = PA_RouteFind(controlledEntity->origin, vPos,
                                             m_vRoute, 64);
                static int lastRouteLog = 0;
                if (m_iRouteCount > 0 && level.inttime >= lastRouteLog + 5000) {
                    lastRouteLog = level.inttime;
                    gi.Printf("PA_BotRoute: %s route %i waypoints to (%.0f %.0f %.0f)\n",
                              controlledEntity->client
                                  ? controlledEntity->client->pers.netname : "?",
                              m_iRouteCount, vPos.x, vPos.y, vPos.z);
                }
            }
        }
        return;
    }

    m_pPath->FindPath(controlledEntity->origin, vPos, parameters);

    NewMove();

    if (!m_pPath->GetNodeCount()) {
        if (PA_BotSteerActive()) {
            m_bPADirect     = true;
            m_vCurrentGoal  = m_vTargetPos;
            m_iLastMoveTime = level.inttime;
            return;
        }
        m_bPathing = false;
        return;
    }
    m_bPADirect = false;

    m_iLastMoveTime = level.inttime;
    CheckEndPos(controlledEntity);
}

/*
====================
MoveToBestAttractivePoint

Move to the nearest attractive point with a minimum priority
Returns true if no attractive point was found
====================
*/
bool BotMovement::MoveToBestAttractivePoint(int iMinPriority)
{
    Container<AttractiveNode *> list;
    AttractiveNode             *bestNode;
    float                       bestDistanceSquared;
    int                         bestPriority;

    if (m_pPrimaryAttract) {
        MoveTo(m_pPrimaryAttract->origin);

        if (!IsMoving()) {
            m_pPrimaryAttract = NULL;
        } else {
            if (MoveDone()) {
                if (!m_fAttractTime) {
                    m_fAttractTime = level.time + m_pPrimaryAttract->m_fMaxStayTime;
                }
                if (level.time > m_fAttractTime) {
                    nodeAttract_t *a  = new nodeAttract_t;
                    a->m_fRespawnTime = level.time + m_pPrimaryAttract->m_fRespawnTime;
                    a->m_pNode        = m_pPrimaryAttract;

                    m_pPrimaryAttract = NULL;
                }
            }

            return true;
        }
    }

    if (!attractiveNodes.NumObjects()) {
        return false;
    }

    bestNode            = NULL;
    bestDistanceSquared = 99999999.0f;
    bestPriority        = iMinPriority;

    for (int i = attractiveNodes.NumObjects(); i > 0; i--) {
        AttractiveNode *node = attractiveNodes.ObjectAt(i);
        float           distSquared;
        bool            m_bRespawning = false;

        for (int j = m_attractList.NumObjects(); j > 0; j--) {
            AttractiveNode *node2 = m_attractList.ObjectAt(j)->m_pNode;

            if (node2 == node) {
                m_bRespawning = true;
                break;
            }
        }

        if (m_bRespawning) {
            continue;
        }

        if (node->m_iPriority < bestPriority) {
            continue;
        }

        if (!node->CheckTeam(controlledEntity)) {
            continue;
        }

        distSquared = VectorLengthSquared(controlledEntity->origin - node->origin);

        if (node->m_fMaxDistanceSquared >= 0 && distSquared > node->m_fMaxDistanceSquared) {
            continue;
        }

        if (!CanMoveTo(node->origin)) {
            continue;
        }

        if (distSquared < bestDistanceSquared) {
            bestDistanceSquared = distSquared;
            bestNode            = node;
            bestPriority        = node->m_iPriority;
        }
    }

    if (bestNode) {
        m_pPrimaryAttract = bestNode;
        m_fAttractTime    = 0;
        MoveTo(bestNode->origin);
        return true;
    } else {
        // No attractive point found
        return false;
    }
}

/*
====================
NewMove

Called when there is a new move
====================
*/
void BotMovement::NewMove()
{
    m_bPathing         = true;
    m_vLastCheckPos[0] = controlledEntity->origin;
    m_vLastCheckPos[1] = controlledEntity->origin;
}

void BotMovement::CalculateBestFrontAvoidance(
    const Vector& targetOrg, float maxDist, const Vector& forward, const Vector& right, float& bestFrac, Vector& bestPos
)
{
    Vector  mins, maxs;
    bool    wasOnGround = true;
    Vector  start, step;
    Vector  entityStepOrg;
    trace_t trace;
    int     i;

    bestFrac = 0;
    bestPos  = vec_zero;

    mins = controlledEntity->mins;
    maxs = controlledEntity->maxs;
    maxs.z -= STEPSIZE;
    entityStepOrg = controlledEntity->origin + Vector(0, 0, STEPSIZE);

    for (i = 1; i < 5; i++) {
        start = entityStepOrg - forward + right * (32 * i);
        if (i == 1) {
            step = start;
        }

        //
        // Trace to the right
        //
        trace = G_Trace(entityStepOrg, mins, maxs, start, controlledEntity, MASK_PLAYERSOLID, qtrue, "GetCurrentDelta");

        if (trace.startsolid || trace.fraction <= 0) {
            break;
        }

        start   = trace.endpos;
        start.z = step.z;

        // Make sure the bot can jump after falling
        trace = G_Trace(
            start,
            mins,
            maxs,
            start - Vector(0, 0, STEPSIZE + STEPSIZE * 3),
            controlledEntity,
            MASK_PLAYERSOLID,
            qtrue,
            "GetCurrentDelta"
        );
        if (trace.fraction == 1) {
            if (!wasOnGround) {
                break;
            }

            wasOnGround = false;
            continue;
        }

        wasOnGround = true;
        step        = trace.endpos;

        //
        // Trace from the right to the node
        //
        trace = G_Trace(start, mins, maxs, targetOrg, controlledEntity, MASK_PLAYERSOLID, qtrue, "GetCurrentDelta");
        if (trace.fraction == 0) {
            trace = G_Trace(
                start,
                mins,
                maxs,
                start + forward * Q_min(maxDist, 64),
                controlledEntity,
                MASK_PLAYERSOLID,
                qtrue,
                "GetCurrentDelta"
            );
            trace = G_Trace(
                trace.endpos, mins, maxs, targetOrg, controlledEntity, MASK_PLAYERSOLID, qtrue, "GetCurrentDelta"
            );
        }

        if (trace.fraction > bestFrac) {
            bestFrac = trace.fraction;
            bestPos  = start;
        }
        if (trace.fraction >= 0.999) {
            break;
        }
    }
}

Vector BotMovement::FixDeltaFromCollision(const Vector& delta)
{
    trace_t trace;
    Vector  stepOrg;
    Vector  mins;
    Vector  maxs;
    Vector  newDelta;
    Vector  angles;
    Vector  forward, right, up;
    Vector  target;
    Vector  targetStepOrg;
    Vector  dest;
    Vector  front;
    float   dist;
    float   maxDist;

    if (controlledEntity->GetLadder()) {
        return delta;
    }

    // PA direct steering has no navmesh to keep it off walls, so
    // probe more often than the path-following default.
    if (level.inttime < m_iCollisionCheckTime + (m_bPADirect ? 150 : 250) || m_bJump) {
        if (m_bAvoidCollision) {
            newDelta = m_vTempCollisionAvoidance - controlledEntity->origin;
            if (newDelta.lengthSquared() > Square(16)) {
                // Not reached
                return newDelta;
            }

            // Path has been reached so clear the collision
            m_bAvoidCollision = false;
        }

        return delta;
    }

    m_iCollisionCheckTime = level.inttime;
    m_bAvoidCollision     = false;

    dest     = controlledEntity->origin + delta;
    newDelta = delta;
    dist     = VectorNormalize2(newDelta, forward);
    VectorToAngles(forward, angles);
    AngleVectors(angles, forward, right, up);

    mins = controlledEntity->mins;
    maxs = controlledEntity->maxs;
    maxs.z -= STEPSIZE;

    // 32u at 287u/s run speed is ~0.1s of warning; PA bots steer
    // straight at targets over terrain, so look ~0.35s ahead.
    maxDist = m_bPADirect
                  ? Q_min(dist, Q_clamp_float(controlledEntity->velocity.length() * 0.35f, 48.0f, 128.0f))
                  : Q_min(dist, 32);

    stepOrg       = controlledEntity->origin + Vector(0, 0, STEPSIZE);
    target        = controlledEntity->origin + forward * maxDist;
    targetStepOrg = target + Vector(0, 0, STEPSIZE);

    trace = G_Trace(stepOrg, mins, maxs, targetStepOrg, controlledEntity, MASK_PLAYERSOLID, qtrue, "GetCurrentDelta");
    if (trace.fraction < 1.0) {
        //
        // Try to use a flat plane instead
        //

        trace_t tmpTrace;
        Vector  forwardXY, rightXY, upXY;
        Vector  targetXY, targetStepOrgXY;

        angles.x = 0;
        AngleVectors(angles, forwardXY, rightXY, upXY);
        targetXY        = controlledEntity->origin + forwardXY * maxDist + Vector(0, 0, STEPSIZE);
        targetStepOrgXY = targetXY + Vector(0, 0, STEPSIZE);

        tmpTrace =
            G_Trace(stepOrg, mins, maxs, targetStepOrgXY, controlledEntity, MASK_PLAYERSOLID, qtrue, "GetCurrentDelta");

        if (tmpTrace.fraction > trace.fraction) {
            trace   = tmpTrace;
            forward = forwardXY;
            right   = rightXY;
            up      = upXY;
            target  = targetXY;
        }
    }

    // Walkable slope, not a wall: the probe runs at step height,
    // so PA terrain rising >STEPSIZE over the 32u probe read as a
    // blocking obstacle and bots steered sideways on every
    // moderate uphill.  Same MIN_WALK_NORMAL limit as pmove.
    if (trace.fraction < 1.0 && trace.plane.normal[2] >= MIN_WALK_NORMAL) {
        return delta;
    }

    if (trace.fraction < 1.0) {
        Vector start, step;
        float  bestLeftFrac = 0, bestRightFrac = 0;
        Vector bestLeftPos, bestRightPos;

        // 0 = parallel
        // -1 = perpendicular
        // If it's near parallel use the trace normal
        if (DotProduct(trace.plane.normal, forward) < -0.75) {
            VectorCopy(trace.plane.normal, forward);
            VectorNegate(forward, forward);
            VectorToAngles(forward, angles);
            AngleVectors(angles, forward, right, up);
        }

        //
        // Try to resolve following situation (schema from top):
        //
        // ┌───┐
        // ↑   │
        // p▌  t   ← Must be able to avoid the obstacle in front and move left or right, to target
        // ↓   ↑
        // └─→─┘
        //
        CalculateBestFrontAvoidance(target, 64, forward, right, bestRightFrac, bestRightPos);

        if (bestRightFrac != 1) {
            CalculateBestFrontAvoidance(target, 64, forward, -right, bestLeftFrac, bestLeftPos);
        }

        if (bestLeftFrac != 0 || bestRightFrac != 0) {
            m_bAvoidCollision = true;

            //
            // By default use the one with higher fraction
            //
            if (bestLeftFrac > bestRightFrac) {
                m_vTempCollisionAvoidance = bestLeftPos + forward * (m_bPADirect ? 96 : 64);
            } else if (bestLeftFrac < bestRightFrac) {
                m_vTempCollisionAvoidance = bestRightPos + forward * (m_bPADirect ? 96 : 64);
            } else {
                // Randomly choose direction if both are the same
                if (Vector::DistanceSquared(bestLeftPos, dest) > Vector::DistanceSquared(bestRightPos, dest)) {
                    m_vTempCollisionAvoidance = bestRightPos + forward * (m_bPADirect ? 96 : 64);
                } else {
                    m_vTempCollisionAvoidance = bestLeftPos + forward * (m_bPADirect ? 96 : 64);
                }
            }

            //
            // If falling, make sure to use the one that won't fall
            //
#if 0
            if (leftFallTrace.fraction != rightFallTrace.fraction
                && (leftFallTrace.fraction != 1 || rightFallTrace.fraction != 1)) {
                if (leftFallTrace.fraction == 1 && bestRightFrac) {
                    m_vTempCollisionAvoidance = bestRightPos + forward * (m_bPADirect ? 96 : 64);
                } else if (rightFallTrace.fraction == 1 && bestLeftFrac) {
                    m_vTempCollisionAvoidance = bestLeftPos + forward * (m_bPADirect ? 96 : 64);
                }
            }
#endif

            return m_vTempCollisionAvoidance - controlledEntity->origin;
        }
    }

    return delta;
}

/*
====================
CanMoveTo

Returns true if the bot has done moving
====================
*/
bool BotMovement::CanMoveTo(Vector vPos)
{
    if (PA_BotSteerActive()) {
        return true; // direct steering attempts it; no path to test
    }
    PathSearchParameter parameters;
    parameters.fallHeight = maxFallHeight;
    parameters.entity     = controlledEntity;
    return m_pPath->TestPath(controlledEntity->origin, vPos, parameters);
}

/*
====================
MoveDone

Returns true if the bot has done moving
====================
*/
bool BotMovement::MoveDone()
{
    if (!m_bPathing) {
        return true;
    }

    if (m_iTempAwayState != 0) {
        return false;
    }

    if (!m_pPath->GetNodeCount()) {
        if (m_bPADirect) {
            return (m_vTargetPos - controlledEntity->origin).lengthXYSquared() <= Square(64);
        }
        return true;
    }

    Vector delta = m_pPath->GetDestination() - controlledEntity->origin;
    if (delta.lengthXYSquared() < Square(16) && (m_pPath->GetNodeCount() == 1 || delta.z < controlledEntity->maxs.z)) {
        return true;
    }

    return false;
}

/*
====================
IsMoving

Returns true if the bot has a current path
====================
*/
bool BotMovement::IsMoving(void)
{
    return m_bPathing;
}

/*
====================
ClearMove

Stop the bot from moving
====================
*/
void BotMovement::ClearMove(void)
{
    m_bPathing        = false;
    m_bPADirect       = false;
    m_bSmoothDirValid = false;
    m_iNumBlocks      = 0;
    m_iRouteCount     = 0;
    m_iRouteIdx       = 0;

    if (m_pPath) {
        m_pPath->Clear();
    }
}

/*
====================
GetCurrentGoal

Return the current goal, usually the nearest node the player should look at
====================
*/
Vector BotMovement::GetCurrentGoal() const
{
    if (!m_pPath || !m_pPath->GetNodeCount()) {
        return m_vCurrentGoal;
    }

    if (!m_pPath->HasReachedGoal(controlledEntity->origin) && m_pPath->GetNodeCount()) {
        const Vector delta = m_pPath->GetCurrentDelta();
        return controlledEntity->origin + Vector(delta[0], delta[1], 0);
    }

    return controlledEntity->origin;
}

Vector BotMovement::GetCurrentPathDirection() const
{
    if (!m_pPath || m_bPADirect || !m_pPath->GetNodeCount()) {
        // PA direct steering has no path nodes; the pather's
        // direction is stale/zero, which faced wandering bots
        // along +X instead of where they were running.
        return m_vCurrentDir;
    }
    return m_pPath->GetCurrentDirection();
}
