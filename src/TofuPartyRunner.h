/*
 * Tofu Worldview: starts dungeon clears for autonomous alt parties (mod-autonomous-altbots Tofu fork).
 *
 * mod-autonomous-altbots queues a party through the Dungeon Finder and files a request with the Tofu playerbots fork
 * (TofuAutonomousAlt::RequestDungeonClear). Once every member of the leader's group is inside the dungeon, this runner
 * issues `dc on` to the elected leader tank with the party leader as the issuer (DcOnAction authorizes Tofu party
 * members), with WaitAtBoss off and, for Hardcore parties, PostCombatRez off. The run's end is reported back from
 * DcActionShared::DisableDungeonClear.
 */

#ifndef _DUNGEON_CLEAR_TOFU_PARTY_RUNNER_H
#define _DUNGEON_CLEAR_TOFU_PARTY_RUNNER_H

#include "Define.h"

namespace TofuPartyRunner
{
    void Tick(uint32 diff);
}

#endif
