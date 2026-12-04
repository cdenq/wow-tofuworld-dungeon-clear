/*
 * Tofu Worldview: starts dungeon clears for autonomous alt parties. See TofuPartyRunner.h.
 */

#include "TofuPartyRunner.h"

#include "Event.h"
#include "Group.h"
#include "GroupReference.h"
#include "LFGMgr.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Timer.h"

#include <unordered_map>

#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "TofuAutonomousAlt.h"

#include "DcStrategyGate.h"
#include "Ai/Dungeon/DungeonClear/Data/DungeonWingRegistry.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLeaderSignal.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRun.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRunWing.h"

namespace
{
    constexpr uint32 kTickMs = 1000;
    constexpr uint32 kNoTankGiveUpMs = 90 * IN_MILLISECONDS;
    // From the first pass that finds the leader in the dungeon: the whole group never got inside, or `dc on` kept
    // being refused. Not from the request's `since`, which is stamped at the Dungeon Finder join and includes the queue.
    constexpr uint32 kStartGiveUpMs = 90 * IN_MILLISECONDS;
    // At most one `dc on` attempt per request this often (a refusal logs a warning).
    constexpr uint32 kDcOnRetryMs = 10 * IN_MILLISECONDS;

    // Runner-local state of one request, keyed by the party leader. Touched only from Tick (world thread).
    struct RequestState
    {
        uint32 since = 0;            // the request's `since`; a different value means a new request
        bool seenInDungeon = false;
        uint32 inDungeonSince = 0;   // getMSTime() of the first pass that found the leader in the dungeon
        bool triedDcOn = false;
        uint32 lastDcOnAt = 0;
        ObjectGuid tank;             // the tank given the per-run overrides (DcSettings run owner)
        bool endReported = false;    // the runner reported the run's end itself (gave up, or the tank is gone)
    };

    std::unordered_map<ObjectGuid, RequestState> g_States;

    uint32 g_Elapsed = 0;

    // Every online member of the group is on the leader's dungeon instance, in world and not teleporting.
    bool GroupInside(Player* leader, Group* group)
    {
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member)
                continue;

            if (!member->IsInWorld() || member->IsBeingTeleported() || member->GetMapId() != leader->GetMapId() ||
                member->GetInstanceId() != leader->GetInstanceId())
                return false;
        }
        return true;
    }

    // A started run reports its end from DcActionShared::DisableDungeonClear, which the fork drops when the tank has
    // no group. When the run's tank is no longer in the leader's group (logged out or removed) and no member still
    // runs a clear, report the end here, once. A tank still in the group with its run off ended normally and has
    // reported already.
    void CheckTankGone(TofuAutonomousAlt::DungeonClearRequest const& request)
    {
        auto itr = g_States.find(request.leader);
        if (itr == g_States.end() || itr->second.endReported || itr->second.tank.IsEmpty())
            return;

        Player* leader = ObjectAccessor::FindPlayer(request.leader);
        Group* group = leader ? leader->GetGroup() : nullptr;
        if (!group)
            return;

        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            PlayerbotAI* memberAI = member ? GET_PLAYERBOT_AI(member) : nullptr;
            if (memberAI && DcRun::Of(memberAI).enabled)
                return;
        }

        Player* tank = ObjectAccessor::FindPlayer(itr->second.tank);
        if (tank && tank->GetGroup() == group)
            return;

        LOG_INFO("playerbots.dungeonclear", "TOFU party of {}: the clear's tank left the group; reporting the run ended",
                 leader->GetName());
        TofuAutonomousAlt::ReportDungeonClearEnded(leader, false);
        itr->second.endReported = true;
    }
}

namespace TofuPartyRunner
{
    void Tick(uint32 diff)
    {
        g_Elapsed += diff;
        if (g_Elapsed < kTickMs)
            return;
        g_Elapsed = 0;

        uint32 const now = getMSTime();
        std::vector<TofuAutonomousAlt::DungeonClearRequest> const requests = TofuAutonomousAlt::GetDungeonClearRequests();

        // Forget requests the module has cancelled.
        for (auto itr = g_States.begin(); itr != g_States.end();)
        {
            bool live = false;
            for (TofuAutonomousAlt::DungeonClearRequest const& request : requests)
                if (request.leader == itr->first)
                    live = true;

            if (live)
                ++itr;
            else
            {
                // The run is over: drop the per-run overrides given to its tank.
                if (!itr->second.tank.IsEmpty())
                    DcSettings::ClearRun(itr->second.tank);
                itr = g_States.erase(itr);
            }
        }

        for (TofuAutonomousAlt::DungeonClearRequest const& request : requests)
        {
            if (request.started)
            {
                CheckTankGone(request);
                continue;
            }

            Player* leader = ObjectAccessor::FindPlayer(request.leader);
            Group* group = leader ? leader->GetGroup() : nullptr;
            if (!leader || !group || !leader->IsInWorld() || !leader->GetMap() || !leader->GetMap()->IsDungeon())
                continue;

            RequestState& state = g_States[request.leader];
            if (state.since != request.since)
            {
                state = RequestState();
                state.since = request.since;
            }
            if (!state.seenInDungeon)
            {
                state.seenInDungeon = true;
                state.inDungeonSince = now;
            }
            bool const startTimedOut = getMSTimeDiff(state.inDungeonSince, now) > kStartGiveUpMs;

            if (!GroupInside(leader, group))
            {
                if (startTimedOut)
                {
                    LOG_INFO("playerbots.dungeonclear", "TOFU party of {}: the group never got inside the dungeon; giving up",
                             leader->GetName());
                    TofuAutonomousAlt::MarkDungeonClearStarted(request.leader);
                    TofuAutonomousAlt::ReportDungeonClearEnded(leader, false);
                    state.endReported = true;
                }
                continue;
            }

            Player* tank = DcLeaderSignal::FindLeaderTank(leader);
            PlayerbotAI* tankAI = tank ? GET_PLAYERBOT_AI(tank) : nullptr;
            if (!tankAI)
            {
                if (getMSTimeDiff(request.since, now) > kNoTankGiveUpMs)
                {
                    LOG_INFO("playerbots.dungeonclear", "TOFU party of {}: no tank bot to lead the clear; giving up",
                             leader->GetName());
                    TofuAutonomousAlt::MarkDungeonClearStarted(request.leader);
                    TofuAutonomousAlt::ReportDungeonClearEnded(leader, false);
                    state.endReported = true;
                }
                continue;
            }

            if (state.triedDcOn)
            {
                if (startTimedOut)
                {
                    LOG_INFO("playerbots.dungeonclear", "TOFU party of {}: dc on was refused; giving up", leader->GetName());
                    TofuAutonomousAlt::MarkDungeonClearStarted(request.leader);
                    TofuAutonomousAlt::ReportDungeonClearEnded(leader, false);
                    state.endReported = true;
                    continue;
                }
                if (getMSTimeDiff(state.lastDcOnAt, now) < kDcOnRetryMs)
                    continue;
            }

            if (!state.tank.IsEmpty() && state.tank != tank->GetGUID())
                DcSettings::ClearRun(state.tank);
            state.tank = tank->GetGUID();

            // Never wait for a human at a boss; a Hardcore death must end the run, not be resurrected. A normal run
            // resurrects as the conf says, whatever an earlier Hardcore run left on this tank.
            DcSettings::SetOverride(tank->GetGUID(), "WaitAtBoss", 0.0);
            if (request.hardcore)
                DcSettings::SetOverride(tank->GetGUID(), "PostCombatRez", 0.0);
            else
                DcSettings::ResetOverride(tank->GetGUID(), "PostCombatRez");

            DcStrategyGate::Reconcile(tank);

            // Split maps (Blackrock Spire and Depths, Maraudon): clear the wing the group was queued for.
            uint32 const lfgDungeon = sLFGMgr->GetDungeon(group->GetGUID());
            if (DungeonWing const* wing = DungeonWingRegistry::WingForLfgDungeon(tank->GetMapId(), lfgDungeon))
                DcRunWing::Set(tank, *wing, DcRunWing::Source::Lfg);

            state.triedDcOn = true;
            state.lastDcOnAt = now;
            tankAI->DoSpecificAction("dc on", Event("dc", "", leader), true);
            if (DcRun::Of(tankAI).enabled)
            {
                TofuAutonomousAlt::MarkDungeonClearStarted(request.leader);
                LOG_INFO("playerbots.dungeonclear", "TOFU party of {}: dungeon clear started by {}{}",
                         leader->GetName(), tank->GetName(), request.hardcore ? " (Hardcore: no resurrection)" : "");
            }
        }
    }
}
