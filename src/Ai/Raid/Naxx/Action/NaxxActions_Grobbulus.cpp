/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <array>
#include <cmath>

#include "Creature.h"
#include "Group.h"
#include "NaxxActions.h"
#include "Playerbots.h"
#include "Timer.h"

namespace
{
constexpr uint32 NPC_GROBBULUS_POISON_CLOUD = 16363;
constexpr float CLOUD_SEARCH_RANGE = 80.0f;
constexpr float CLOUD_MARGIN = 5.5f;             // the cloud grows 0.25 yd/s while the carrier runs
constexpr float OTHER_CARRIER_DISTANCE = 15.0f;  // two carriers at once late in the fight must not share a spot
constexpr float ARRIVE_DISTANCE = 3.0f;
constexpr float TANGENT_MIN = 0.2f;  // |sin| below this: the boss faces the wall or the centre
constexpr uint32 KEEP_SPOT_MS = 12000;

// Candidate spots as (arc behind the boss in radians, ring radius), in order of preference: about 25 yd behind
// the boss along the kite circle first, then farther back, then a ring a little inside it.
constexpr std::array<std::pair<float, float>, 6> RUN_SPOTS = {
    {{0.75f, 33.0f}, {1.1f, 33.0f}, {0.75f, 27.0f}, {1.45f, 33.0f}, {1.1f, 27.0f}, {0.5f, 33.0f}}};
}  // namespace

bool GrobbulusInjectionRunAction::isUseful()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "grobbulus");
    return boss && boss->GetVictim() != bot;  // whoever holds the boss keeps it where it is
}

bool GrobbulusInjectionRunAction::Arrived() const
{
    return _destMs && bot->GetExactDist2d(_destX, _destY) < ARRIVE_DISTANCE;
}

bool GrobbulusInjectionRunAction::IsSafeSpot(std::list<Creature*> const& clouds, float x, float y,
                                             bool checkCarriers) const
{
    for (Creature const* cloud : clouds)
    {
        if (cloud->IsAlive() && cloud->GetExactDist2d(x, y) < cloud->GetCombatReach() + CLOUD_MARGIN)
            return false;
    }

    // Other carriers are only looked at when picking a spot: re-checking them every tick would make two carriers
    // chase each other away from their spots.
    Group* group = checkCarriers ? bot->GetGroup() : nullptr;
    if (!group)
        return true;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member == bot || !member->IsAlive() || member->GetMapId() != bot->GetMapId())
            continue;

        if (member->GetExactDist2d(x, y) < OTHER_CARRIER_DISTANCE && botAI->HasAura("mutating injection", member))
            return false;
    }

    return true;
}

bool GrobbulusInjectionRunAction::Execute(Event /*event*/)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "grobbulus");
    if (!boss)
        return false;

    std::list<Creature*> clouds;
    boss->GetCreatureListWithEntryInGrid(clouds, NPC_GROBBULUS_POISON_CLOUD, CLOUD_SEARCH_RANGE);

    uint32 now = getMSTime();
    bool keepSpot = _destMs && now - _destMs < KEEP_SPOT_MS && IsSafeSpot(clouds, _destX, _destY, false);
    if (!keepSpot)
    {
        float bossAngle =
            std::atan2(boss->GetPositionY() - GrobbulusRoom::CENTER_Y, boss->GetPositionX() - GrobbulusRoom::CENTER_X);
        // The boss faces the tank, so its facing tells which way the kite goes along the circle; the bots' own
        // rotation (angle up) is the fallback when the boss faces the wall or the centre.
        float tangent = std::sin(boss->GetOrientation() - bossAngle);
        float travel = tangent < -TANGENT_MIN ? -1.0f : 1.0f;

        auto spotOf = [&](std::pair<float, float> const& spot)
        {
            float angle = bossAngle - travel * spot.first;
            return std::make_pair(GrobbulusRoom::CENTER_X + std::cos(angle) * spot.second,
                                  GrobbulusRoom::CENTER_Y + std::sin(angle) * spot.second);
        };

        std::pair<float, float> chosen = spotOf(RUN_SPOTS.front());  // nearest spot behind the boss is the fallback
        for (auto const& spot : RUN_SPOTS)
        {
            auto const [x, y] = spotOf(spot);
            if (IsSafeSpot(clouds, x, y, true))
            {
                chosen = {x, y};
                break;
            }
        }

        _destX = chosen.first;
        _destY = chosen.second;
        _destZ = bot->GetPositionZ();
        _destMs = now;
    }

    if (Arrived())
        return false;

    return MoveTo(bot->GetMapId(), _destX, _destY, _destZ, false, false, false, false,
                  MovementPriority::MOVEMENT_COMBAT);
}

uint32 GrobbulusRotateAction::GetCurrWaypoint()
{
    uint32 current = FindNearestWaypoint();
    if (clockwise)
        return (current + 1) % intervals;

    return (current + intervals - 1) % intervals;
}
