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
        for (TofuAutonomousAlt::DungeonClearRequest const& request : TofuAutonomousAlt::GetDungeonClearRequests())
        {
            if (request.started)
                continue;

            Player* leader = ObjectAccessor::FindPlayer(request.leader);
            Group* group = leader ? leader->GetGroup() : nullptr;
            if (!leader || !group || !leader->IsInWorld() || !leader->GetMap() || !leader->GetMap()->IsDungeon())
                continue;

            if (!GroupInside(leader, group))
                continue;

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
                }
                continue;
            }

            // Never wait for a human at a boss; a Hardcore death must end the run, not be resurrected.
            DcSettings::SetOverride(tank->GetGUID(), "WaitAtBoss", 0.0);
            if (request.hardcore)
                DcSettings::SetOverride(tank->GetGUID(), "PostCombatRez", 0.0);

            DcStrategyGate::Reconcile(tank);

            // Split maps (Blackrock Spire and Depths, Maraudon): clear the wing the group was queued for.
            uint32 const lfgDungeon = sLFGMgr->GetDungeon(group->GetGUID());
            if (DungeonWing const* wing = DungeonWingRegistry::WingForLfgDungeon(tank->GetMapId(), lfgDungeon))
                DcRunWing::Set(tank, *wing, DcRunWing::Source::Lfg);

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
