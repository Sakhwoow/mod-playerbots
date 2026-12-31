/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GenericSpellActions.h"
#include "ICCActions.h"
#include "ICCTriggers.h"
#include "Multiplier.h"
#include "NearestNpcsValue.h"
#include "ObjectAccessor.h"
#include "Playerbots.h"
#include "RtiValue.h"
#include "Vehicle.h"

#include <algorithm>
#include <array>
#include <limits>

static float const BPC_FLOOR_Z = 361.18222f;

bool IccBpcKelesethTankAction::Execute(Event /*event*/)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "prince keleseth");
    if (!boss)
        return false;

    static float const Z_TELEPORT_THRESHOLD = 6.0f;

    // Teleport Z-axis back to center-level if the bot is significantly off in Z
    float centerZ = ICC_BPC_CENTER_POSITION.GetPositionZ();
    if (std::abs(bot->GetPositionZ() - centerZ) > Z_TELEPORT_THRESHOLD)
    {
        bot->TeleportTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), centerZ, bot->GetOrientation());
        return false;
    }

    if (!PlayerbotAI::IsAssistTank(bot))
    {
        // Non-assist-tank: pull toward center if too far
        static float const CENTER_MOVE_THRESHOLD = 30.0f;
        static float const MOVE_INCREMENT = 15.0f;
        float distToCenter = bot->GetExactDist2d(ICC_BPC_CENTER_POSITION);
        if (distToCenter > CENTER_MOVE_THRESHOLD)
        {
            float dirX = ICC_BPC_CENTER_POSITION.GetPositionX() - bot->GetPositionX();
            float dirY = ICC_BPC_CENTER_POSITION.GetPositionY() - bot->GetPositionY();
            float length = std::sqrt(dirX * dirX + dirY * dirY);
            if (length > 0.001f)
            {
                dirX /= length;
                dirY /= length;
                float needed = distToCenter - CENTER_MOVE_THRESHOLD;
                float step = std::min(MOVE_INCREMENT, needed);
                float moveX = bot->GetPositionX() + dirX * step;
                float moveY = bot->GetPositionY() + dirY * step;
                MoveTo(bot->GetMapId(), moveX, moveY, bot->GetPositionZ(), false, false, false, false, MovementPriority::MOVEMENT_COMBAT);
                return false;
            }
        }
    }

    if (!PlayerbotAI::IsAssistTank(bot))
        return false;

    bool const isBossVictim = boss->GetVictim() == bot;

    if (!isBossVictim)
    {
        IccCastClassTaunt(bot, botAI, boss);
        bot->SetTarget(boss->GetGUID());
        bot->SetFacingToObject(boss);
    }
    else
    {
        // Collect stray Dark Nuclei via taunt, move toward if out of range
        static float const TAUNT_RANGE = 30.0f;
        std::list<Creature*> nuclei;
        bot->GetCreatureListWithEntryInGrid(nuclei, NPC_DARK_NUCLEUS, 100.0f);

        // In 25-man multiple nuclei spawn simultaneously — taunt all in range per tick,
        // then move toward the first one that is out of taunt range.
        Creature* outOfRangeNucleus = nullptr;
        for (Creature* nucleus : nuclei)
        {
            if (!nucleus || !nucleus->IsAlive() || nucleus->GetVictim() == bot)
                continue;

            float dist = bot->GetExactDist2d(nucleus);
            if (dist <= TAUNT_RANGE)
                IccCastClassTaunt(bot, botAI, nucleus);
            else if (!outOfRangeNucleus)
                outOfRangeNucleus = nucleus;
        }

        if (outOfRangeNucleus)
        {
            float dist = bot->GetExactDist2d(outOfRangeNucleus);
            float dirX = outOfRangeNucleus->GetPositionX() - bot->GetPositionX();
            float dirY = outOfRangeNucleus->GetPositionY() - bot->GetPositionY();
            float length = std::sqrt(dirX * dirX + dirY * dirY);
            if (length > 0.001f)
            {
                dirX /= length;
                dirY /= length;
                static float const NUCLEUS_MOVE_STEP = 10.0f;
                static float const NUCLEUS_APPROACH_BUFFER = 5.0f;
                float step = std::min(NUCLEUS_MOVE_STEP, dist - TAUNT_RANGE + NUCLEUS_APPROACH_BUFFER);
                float moveX = bot->GetPositionX() + dirX * step;
                float moveY = bot->GetPositionY() + dirY * step;
                MoveTo(bot->GetMapId(), moveX, moveY, bot->GetPositionZ(),
                       false, false, false, false, MovementPriority::MOVEMENT_COMBAT);
            }
            return false;
        }
    }

    bot->SetTarget(boss->GetGUID());
    bot->SetFacingToObject(boss);
    Attack(boss);

    return false;
}

bool IccBpcMainTankAction::Execute(Event /*event*/)
{
    if (!PlayerbotAI::IsMainTank(bot))
    {
        if (PlayerbotAI::IsTank(bot))
            MarkEmpoweredPrince();
        return false;
    }

    Unit* valanar = AI_VALUE2(Unit*, "find target", "prince valanar");
    Unit* taldaram = AI_VALUE2(Unit*, "find target", "prince taldaram");

    bool const isVictimOfValanar = valanar && valanar->GetVictim() == bot;
    bool const isVictimOfTaldaram = taldaram && taldaram->GetVictim() == bot;

    // The main tank holds the princes where he meets them. He used to walk them back to ICC_BPC_MT_POSITION
    // from anywhere farther than 15 yards: after a knockback he dragged them across the room, through the raid
    // and the vortices, with the melee following (#366). Now he only steps back when thrown far out of the room
    // (before the pull the princes stand 42-46 yards from its center).
    static float const MT_LEASH_RADIUS = 45.0f;
    float const distToCenter = bot->GetExactDist2d(ICC_BPC_CENTER_POSITION);
    if ((isVictimOfValanar || isVictimOfTaldaram) && distToCenter > MT_LEASH_RADIUS)
    {
        float const dirX = (ICC_BPC_CENTER_POSITION.GetPositionX() - bot->GetPositionX()) / distToCenter;
        float const dirY = (ICC_BPC_CENTER_POSITION.GetPositionY() - bot->GetPositionY()) / distToCenter;
        float const moveDist = std::min(3.0f, distToCenter - MT_LEASH_RADIUS + 1.0f);
        MoveTo(bot->GetMapId(), bot->GetPositionX() + dirX * moveDist, bot->GetPositionY() + dirY * moveDist,
               bot->GetPositionZ(), false, false, false, false, MovementPriority::MOVEMENT_COMBAT);
    }

    // Taunt princes not targeting us
    if (valanar && !isVictimOfValanar)
    {
        IccCastClassTaunt(bot, botAI, valanar);
        bot->SetTarget(valanar->GetGUID());
        bot->SetFacingToObject(valanar);
        Attack(valanar);
    }

    if (taldaram && !isVictimOfTaldaram)
    {
        IccCastClassTaunt(bot, botAI, taldaram);
        bot->SetTarget(taldaram->GetGUID());
        bot->SetFacingToObject(taldaram);
        Attack(taldaram);
    }

    // Only the princes are tanked here (Dark Nuclei are handled by the Keleseth tank).
    // Never taunt other hostile NPCs: threat/fixate bypasses taunt immunity and would
    // lock a Ball of Flame / Kinetic Bomb onto the tank, breaking that mechanic.

    // Target marking for all tanks, called after main tank priority actions
    if (PlayerbotAI::IsTank(bot))
        MarkEmpoweredPrince();

    return false;
}

bool IccBpcMainTankAction::MarkEmpoweredPrince()
{
    static constexpr uint8 SKULL_RAID_ICON = RtiTargetValue::skullIndex;

    // Find empowered prince (Invocation of Blood)
    Unit* empoweredPrince = nullptr;
    GuidVector const& targets = AI_VALUE(GuidVector, "possible targets");

    for (auto const& targetGuid : targets)
    {
        Unit* unit = botAI->GetUnit(targetGuid);
        if (!unit || !unit->IsAlive())
            continue;

        if (botAI->HasAura("Invocation of Blood", unit))
        {
            uint32 const entry = unit->GetEntry();
            if (entry == NPC_PRINCE_KELESETH || entry == NPC_PRINCE_VALANAR || entry == NPC_PRINCE_TALDARAM)
            {
                empoweredPrince = unit;
                break;
            }
        }
    }

    // Handle marking if we found an empowered prince
    if (empoweredPrince && empoweredPrince->IsAlive())
    {
        Group* group = bot->GetGroup();
        if (group)
        {
            ObjectGuid const currentSkullGuid = group->GetTargetIcon(SKULL_RAID_ICON);
            Unit* markedUnit = botAI->GetUnit(currentSkullGuid);

            // Clear dead marks or marks that are not on empowered prince. Null out
            // markedUnit here too - otherwise the check below still sees the stale
            // guid/unit from before the clear and skips re-marking for a full tick.
            if (markedUnit && (!markedUnit->IsAlive() || markedUnit != empoweredPrince))
            {
                group->SetTargetIcon(SKULL_RAID_ICON, bot->GetGUID(), ObjectGuid::Empty);
                markedUnit = nullptr;
            }

            // Mark alive empowered prince if needed
            if (!markedUnit)
                group->SetTargetIcon(SKULL_RAID_ICON, bot->GetGUID(), empoweredPrince->GetGUID());
        }
    }

    return false;
}

bool IccBpcEmpoweredVortexAction::Execute(Event /*event*/)
{
    Unit* valanar = AI_VALUE2(Unit*, "find target", "prince valanar");
    if (!valanar)
        return false;

    // Check if boss is casting empowered vortex
    bool const isCastingVortex = valanar->HasUnitState(UNIT_STATE_CASTING) &&
                           (valanar->FindCurrentSpellBySpellId(SPELL_EMPOWERED_SHOCK_VORTEX1) ||
                            valanar->FindCurrentSpellBySpellId(SPELL_EMPOWERED_SHOCK_VORTEX2) ||
                            valanar->FindCurrentSpellBySpellId(SPELL_EMPOWERED_SHOCK_VORTEX3) ||
                            valanar->FindCurrentSpellBySpellId(SPELL_EMPOWERED_SHOCK_VORTEX4));

    // Use complex positioning system for empowered vortex
    if (isCastingVortex)
        return HandleEmpoweredVortexSpread();

    // Use simple ranged spreading for non-vortex situations
    return MaintainRangedSpacing();
}

// Empowered Shock Vortex (72039, heroic 73037-73039) hits every player within 30 yards of Valanar and makes each of
// them cast 72038 (25 heroic 72817): 5000-8000 Nature damage and a knockback to every ally within 12 yards of that
// player, the caster itself excluded. Both radii are exact 3D distances (the core adds no combat reach between a
// creature and a player or between two players). A pack of six melee at the boss therefore takes five hits each and
// is thrown around. Only who stands within 30 yards of Valanar during the cast matters, so (#402):
// - 25: ranged dps hold fixed places 26 yards from Valanar and step out to 36 for the cast, healers hold 36; none
//   of them is hit, so none of them throws anyone.
// - 25, melee: a melee bot cannot hit Valanar 12 yards away from his tank (both stand within 4.6 yards of him), so
//   while he is empowered melee bots do not attack him: they hold places 36 yards out (healer ring, then 44) for the
//   whole phase and leave the vortex like the ranged (#402 second report). Standing still also lets Shadow Prison
//   (heroic, a stack per second of movement) fall off; running in and out every cast stacked it over 12, which
//   switched the tactic off for them, and they stayed at the boss during the cast.
// - 25: ranged dps and melee bots do not walk to a target while Valanar is empowered (IccBpcAssistMultiplier);
//   healers still move to heal.
// - 10: melee go for the cast to their own places on a ring of 20 yards around Valanar, 15 yards apart
//   (8 places), none closer than 15 yards to a tank or a ranged member near the vortex, and come back.
// - 15 = 12 yards of 72038 + 1.5 + 1.5 arrival tolerance of both; 36 - 20 = 16 keeps melee off the ranged.
//   The layout was checked by a model of this code over 15200 raids (docs/keeper-server-reports/402-*.md).
namespace
{
float const BPC_SPREAD_DIST = 12.0f;
float const BPC_ROOM_RADIUS = 33.0f;
float const BPC_VORTEX_AVOID_DIST = 12.5f;
// 25, between casts: ranged dps 26 yards from Valanar (24.75 by bot distance, inside SpellDistance 28.5, so the
// class AI does not walk them in), healers 36 (tank at Valanar within HealDistance 38.5)
float const BPC_DPS_RING = 26.0f;
float const BPC_HEAL_RING = 36.0f;
// 25: melee bots left without a place on the healer ring
float const BPC_MELEE_OUT_RING = 44.0f;
float const BPC_SLOT_SPACING = 12.5f;
float const BPC_SLOT_TOLERANCE = 2.5f;
// places are rebuilt when Valanar moved this far (each bot then takes the nearest new place); at 10 a dps bot could
// be 36 yards from him, out of range of most spells
float const BPC_SLOT_REBUILD_DIST = 5.0f;
// slots unused this long (a wipe, a new pull) are built again
uint32 const BPC_SLOT_FORGET_MS = 150000;
// the vortex cast
float const BPC_VORTEX_RADIUS = 30.0f;
float const BPC_CAST_TOLERANCE = 1.5f;
float const BPC_CAST_OUT_RING = 36.0f;
float const BPC_MELEE_RING = 20.0f;
float const BPC_MELEE_SPACING = 15.0f;
float const BPC_HIT_CLEARANCE = 15.0f;
float const BPC_MELEE_HAZARD_RADIUS = BPC_VORTEX_RADIUS + BPC_CAST_TOLERANCE + 2.0f;
uint32 const BPC_MELEE_CAST_MS = 6000;
// the hall is wider than BPC_ROOM_RADIUS (its doors are 58-63 yards from the center); places beyond this are not tried
float const BPC_SLOT_MAX_FROM_CENTER = 55.0f;

bool BpcIsRangedRole(Player* member)
{
    return !PlayerbotAI::IsTank(member) && (PlayerbotAI::IsRanged(member) || PlayerbotAI::IsHeal(member));
}

bool BpcIsMeleeRole(Player* member)
{
    return !PlayerbotAI::IsTank(member) && !PlayerbotAI::IsRanged(member) && !PlayerbotAI::IsHeal(member);
}

// bots with a fixed place while Valanar is empowered: ranged and healers, in 25 also melee (#402)
bool BpcIsSpreadRole(Player* member, bool is25)
{
    return BpcIsRangedRole(member) || (is25 && BpcIsMeleeRole(member));
}

bool BpcIsLivingMember(Player* bot, Player* member)
{
    return member && member->IsAlive() && member->IsInWorld() && member->GetMapId() == bot->GetMapId() &&
           member->GetInstanceId() == bot->GetInstanceId();
}

// k-th place of a fan around baseAngle: 0, +1, -1, +2, -2 ... steps, so the first places face the room center
float BpcFanAngle(float baseAngle, uint32 k, float step)
{
    int32 const idx = (k % 2) ? static_cast<int32>((k + 1) / 2) : -static_cast<int32>(k / 2);
    return baseAngle + static_cast<float>(idx) * step;
}

float BpcAngleToCenter(Unit* from)
{
    return std::atan2(ICC_BPC_CENTER_POSITION.GetPositionY() - from->GetPositionY(),
                      ICC_BPC_CENTER_POSITION.GetPositionX() - from->GetPositionX());
}

// a place on the hall floor that Valanar sees (casters need line of sight to him, walls and the dais edge fail it)
bool BpcCheckPlace(Unit* valanar, float x, float y, Position& out)
{
    if (ICC_BPC_CENTER_POSITION.GetExactDist2d(x, y) > BPC_SLOT_MAX_FROM_CENTER)
        return false;

    float const vz = valanar->GetPositionZ();
    float const h = valanar->GetMap()->GetHeight(valanar->GetPhaseMask(), x, y, vz + 5.0f, true, 15.0f);
    if (h <= INVALID_HEIGHT + 1.0f || std::abs(h - vz) > 5.0f)
        return false;

    if (!valanar->IsWithinLOS(x, y, h))
        return false;

    out.Relocate(x, y, h);
    return true;
}

// usable places of a ring around Valanar, spaced at least BPC_SLOT_SPACING; when the hall cuts the ring and fewer
// than `demand` places remain, more places are put on it (closer than 12 yards, but still fixed)
std::vector<Position> BpcRingPlaces(Unit* valanar, float radius, size_t demand)
{
    std::vector<Position> best;
    if (!demand)
        return best;

    float const baseAngle = BpcAngleToCenter(valanar);
    uint32 const minCount =
        std::max<uint32>(1, static_cast<uint32>(2.0f * static_cast<float>(M_PI) * radius / BPC_SLOT_SPACING));
    for (uint32 n = minCount; n <= minCount * 2; ++n)
    {
        std::vector<Position> places;
        float const step = 2.0f * static_cast<float>(M_PI) / static_cast<float>(n);
        for (uint32 k = 0; k < n; ++k)
        {
            float const a = BpcFanAngle(baseAngle, k, step);
            Position p;
            if (BpcCheckPlace(valanar, valanar->GetPositionX() + radius * std::cos(a),
                              valanar->GetPositionY() + radius * std::sin(a), p))
                places.push_back(p);
        }

        if (places.size() > best.size())
            best.swap(places);
        if (best.size() >= demand)
            break;
    }

    return best;
}

// Gives `bots` the nearest free places, appends all places to the slots and returns the bots left without one.
// Nearest first, so that a rebuild after Valanar moved sends nobody across the ring.
std::vector<Player*> BpcAssignNearest(std::vector<Player*> const& bots, std::vector<Position> const& places,
                                      IcecrownHelpers::IccInstanceState::BpcRangedSlots& st)
{
    uint32 const base = static_cast<uint32>(st.slots.size());
    st.slots.insert(st.slots.end(), places.begin(), places.end());

    std::vector<bool> used(places.size(), false);
    std::vector<bool> placed(bots.size(), false);
    size_t const rounds = std::min(places.size(), bots.size());
    for (size_t round = 0; round < rounds; ++round)
    {
        float best = std::numeric_limits<float>::max();
        size_t bi = 0;
        size_t bp = 0;
        for (size_t i = 0; i < bots.size(); ++i)
        {
            if (placed[i])
                continue;
            for (size_t p = 0; p < places.size(); ++p)
            {
                if (used[p])
                    continue;
                float const d = bots[i]->GetExactDist2d(places[p]);
                if (d < best)
                {
                    best = d;
                    bi = i;
                    bp = p;
                }
            }
        }
        placed[bi] = true;
        used[bp] = true;
        st.owner[bots[bi]->GetGUID()] = base + static_cast<uint32>(bp);
    }

    std::vector<Player*> left;
    for (size_t i = 0; i < bots.size(); ++i)
        if (!placed[i])
            left.push_back(bots[i]);
    return left;
}

// Builds the places of all ranged, healer and melee bots of the group at once (25 only): healers and melee on the
// outer ring out of the vortex (healers first when it is short), melee left over on a ring further out, dps (and
// healers left without an outer place) on the inner one. Each bot takes the nearest place. Rebuilt only when
// Valanar is somewhere else.
void BpcBuildRangedSlots(Player* bot, Group* group, Unit* valanar,
                         IcecrownHelpers::IccInstanceState::BpcRangedSlots& st)
{
    std::vector<Player*> heals;
    std::vector<Player*> melee;
    std::vector<Player*> dps;
    for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
    {
        Player* member = itr->GetSource();
        if (!BpcIsLivingMember(bot, member) || !GET_PLAYERBOT_AI(member) || !BpcIsSpreadRole(member, true))
            continue;
        if (PlayerbotAI::IsHeal(member))
            heals.push_back(member);
        else if (BpcIsMeleeRole(member))
            melee.push_back(member);
        else
            dps.push_back(member);
    }

    st.built = true;
    st.anchor.Relocate(valanar->GetPositionX(), valanar->GetPositionY(), valanar->GetPositionZ());
    st.slots.clear();
    st.owner.clear();

    std::vector<Position> const outerPlaces = BpcRingPlaces(valanar, BPC_HEAL_RING, heals.size() + melee.size());
    std::vector<Player*> healsLeft;
    std::vector<Player*> meleeLeft;
    if (outerPlaces.size() >= heals.size() + melee.size())
    {
        // everyone fits: one nearest-place pass for healers and melee together
        std::vector<Player*> outer = heals;
        outer.insert(outer.end(), melee.begin(), melee.end());
        BpcAssignNearest(outer, outerPlaces, st);
    }
    else
    {
        // the hall cuts the ring: healers keep the places facing the room center (fan order, in healing range of
        // the tank at Valanar), melee take the rest and then a ring further out
        size_t const forHeals = std::min(heals.size(), outerPlaces.size());
        healsLeft = BpcAssignNearest(
            heals, std::vector<Position>(outerPlaces.begin(), outerPlaces.begin() + forHeals), st);
        meleeLeft = BpcAssignNearest(
            melee, std::vector<Position>(outerPlaces.begin() + forHeals, outerPlaces.end()), st);
        if (!meleeLeft.empty())
            meleeLeft =
                BpcAssignNearest(meleeLeft, BpcRingPlaces(valanar, BPC_MELEE_OUT_RING, meleeLeft.size()), st);
    }

    std::vector<Player*> inner = dps;
    inner.insert(inner.end(), healsLeft.begin(), healsLeft.end());
    std::vector<Position> const dpsPlaces = BpcRingPlaces(valanar, BPC_DPS_RING, inner.size());
    std::vector<Player*> const innerLeft = BpcAssignNearest(inner, dpsPlaces, st);

    LOG_INFO("playerbots",
             "[BPC402] places built: outer {} for heal {} melee {}, melee without place {}, dps {}/{} without place "
             "{}, valanar {:.0f} from center",
             outerPlaces.size(), heals.size(), melee.size(), meleeLeft.size(), dpsPlaces.size(), inner.size(),
             innerLeft.size(), valanar->GetExactDist2d(ICC_BPC_CENTER_POSITION));
}

// this bot's fixed place in 25, nullptr when it has none (more bots than places)
Position const* BpcRangedSlot(Player* bot, Group* group, Unit* valanar)
{
    auto& st = IcecrownHelpers::IccState(bot->GetInstanceId()).bpcRangedSlots;
    uint32 const now = getMSTime();
    if (!st.built || st.anchor.GetExactDist2d(valanar) > BPC_SLOT_REBUILD_DIST ||
        getMSTimeDiff(st.lastUse, now) > BPC_SLOT_FORGET_MS)
        BpcBuildRangedSlots(bot, group, valanar, st);
    st.lastUse = now;

    auto it = st.owner.find(bot->GetGUID());
    if (it != st.owner.end() && it->second < st.slots.size())
        return &st.slots[it->second];

    // a bot that joined or came back later takes the first place nobody alive holds; the others keep theirs
    std::vector<bool> taken(st.slots.size(), false);
    for (auto const& own : st.owner)
    {
        Player* holder = ObjectAccessor::FindPlayer(own.first);
        if (own.second < taken.size() && BpcIsLivingMember(bot, holder))
            taken[own.second] = true;
    }
    for (uint32 i = 0; i < taken.size(); ++i)
    {
        if (!taken[i])
        {
            st.owner[bot->GetGUID()] = i;
            return &st.slots[i];
        }
    }

    return nullptr;
}

// A step away from ranged/healer members closer than triggerDist (sum of pushes, up to restoring BPC_SPREAD_DIST),
// never out of the room. Melee and tanks fight at the princes and are not counted (#402).
bool BpcStepOffRangedPeers(Player* bot, Group* group, float triggerDist, float maxStep, float& nearestOut,
                           float& moveX, float& moveY)
{
    bool const is25 = bot->GetMap()->Is25ManRaid();
    float pushX = 0.0f;
    float pushY = 0.0f;
    float nearestDist = triggerDist;
    uint32 crowd = 0;
    for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
    {
        Player* member = itr->GetSource();
        if (member == bot || !BpcIsLivingMember(bot, member) || !BpcIsSpreadRole(member, is25))
            continue;

        float const dist = bot->GetExactDist2d(member);
        if (dist >= triggerDist)
            continue;

        ++crowd;
        nearestDist = std::min(nearestDist, dist);

        float mx = bot->GetPositionX() - member->GetPositionX();
        float my = bot->GetPositionY() - member->GetPositionY();
        float const mlen = std::sqrt(mx * mx + my * my);
        if (mlen < 0.001f)
        {
            // same spot: a fixed direction per bot, so that two bots on one spot part ways
            float const a =
                static_cast<float>(bot->GetGUID().GetCounter() % 360) * static_cast<float>(M_PI) / 180.0f;
            mx = std::cos(a);
            my = std::sin(a);
        }
        else
        {
            mx /= mlen;
            my /= mlen;
        }
        float const weight = BPC_SPREAD_DIST - dist;
        pushX += mx * weight;
        pushY += my * weight;
    }

    if (!crowd)
        return false;

    float const plen = std::sqrt(pushX * pushX + pushY * pushY);
    if (plen < 0.001f)
        return false;

    float const step = std::min(maxStep, BPC_SPREAD_DIST - nearestDist + 1.0f);
    moveX = bot->GetPositionX() + pushX / plen * step;
    moveY = bot->GetPositionY() + pushY / plen * step;

    float const cx = ICC_BPC_CENTER_POSITION.GetPositionX();
    float const cy = ICC_BPC_CENTER_POSITION.GetPositionY();
    float const ddx = moveX - cx;
    float const ddy = moveY - cy;
    float const dFromCenter = std::sqrt(ddx * ddx + ddy * ddy);
    if (dFromCenter > BPC_ROOM_RADIUS)
    {
        moveX = cx + ddx * (BPC_ROOM_RADIUS / dFromCenter);
        moveY = cy + ddy * (BPC_ROOM_RADIUS / dFromCenter);
    }

    nearestOut = nearestDist;
    return bot->GetExactDist2d(moveX, moveY) >= 1.0f;
}

// Members within `radius` of Valanar that a cast place must keep BPC_HIT_CLEARANCE from: tanks (they stay at the
// princes) and, in 10, ranged and healers (they stand still during the cast, #348). In 25 the ranged step out.
// Melee places use the vortex radius plus the ring reach (a tank 32 yards out is not hit, but a melee next to him
// would throw him), the cast-out points of the ranged only the vortex radius (only who is hit throws anyone).
std::vector<Position> BpcCastHazards(Player* bot, Group* group, Unit* valanar, bool withRanged, float radius)
{
    std::vector<Position> hazards;
    for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
    {
        Player* member = itr->GetSource();
        if (!BpcIsLivingMember(bot, member) || BpcIsMeleeRole(member))
            continue;
        if (!PlayerbotAI::IsTank(member) && !withRanged)
            continue;
        if (member->GetExactDist(valanar) > radius)
            continue;
        hazards.push_back(Position(member->GetPositionX(), member->GetPositionY(), member->GetPositionZ()));
    }
    return hazards;
}

bool BpcClearOf(std::vector<Position> const& hazards, Position const& p, float clearance)
{
    for (Position const& h : hazards)
        if (h.GetExactDist2d(p) < clearance)
            return false;
    return true;
}

// places on the melee ring: `count` evenly spread places fanned from the room-center side, turned by `offset`
std::vector<Position> BpcMeleeRingTry(Unit* valanar, std::vector<Position> const& hazards, uint32 count, float offset,
                                      float clearance)
{
    std::vector<Position> places;
    float const step = 2.0f * static_cast<float>(M_PI) / static_cast<float>(count);
    float const base = BpcAngleToCenter(valanar) + offset;
    for (uint32 k = 0; k < count; ++k)
    {
        float const a = BpcFanAngle(base, k, step);
        Position p;
        if (BpcCheckPlace(valanar, valanar->GetPositionX() + BPC_MELEE_RING * std::cos(a),
                          valanar->GetPositionY() + BPC_MELEE_RING * std::sin(a), p) &&
            BpcClearOf(hazards, p, clearance))
            places.push_back(p);
    }
    return places;
}

// Places of all melee bots for one cast, each bot to the nearest free one (short runs, nobody crosses the boss).
// First 15 yards apart (8 places on the ring); when tanks or the hall leave fewer places than melee bots, the ring is
// turned, then 9 or 10 places are tried (closer than 15, logged as crowded). Bots left without a place stay.
void BpcBuildMeleeCast(Player* bot, Group* group, Unit* valanar,
                       IcecrownHelpers::IccInstanceState::BpcMeleeCastPlaces& st)
{
    std::vector<Player*> melee;
    for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
    {
        Player* member = itr->GetSource();
        if (BpcIsLivingMember(bot, member) && GET_PLAYERBOT_AI(member) && BpcIsMeleeRole(member))
            melee.push_back(member);
    }

    st.builtAt = getMSTime();
    st.anchor.Relocate(valanar->GetPositionX(), valanar->GetPositionY(), valanar->GetPositionZ());
    st.place.clear();
    if (melee.empty())
        return;

    std::vector<Position> const hazards =
        BpcCastHazards(bot, group, valanar, !bot->GetMap()->Is25ManRaid(), BPC_MELEE_HAZARD_RADIUS);

    uint32 const wide = static_cast<uint32>(
        2.0f * static_cast<float>(M_PI) / (2.0f * std::asin(BPC_MELEE_SPACING / (2.0f * BPC_MELEE_RING))) + 0.001f);
    float const wideStep = 2.0f * static_cast<float>(M_PI) / static_cast<float>(wide);
    std::vector<Position> places;
    for (float const turn : {0.0f, 0.5f, 0.25f, 0.75f})
    {
        std::vector<Position> tried = BpcMeleeRingTry(valanar, hazards, wide, turn * wideStep, BPC_HIT_CLEARANCE);
        if (tried.size() > places.size())
            places.swap(tried);
        if (places.size() >= melee.size())
            break;
    }

    // more places, 12.4-13.7 yards apart (9 or 10 on the ring: out of the 12 yards of 72038 once the bots reach them),
    // tanks still kept 15 yards off
    bool crowded = false;
    for (uint32 n = wide + 1; n <= wide + 2 && places.size() < melee.size(); ++n)
    {
        for (float const turn : {0.0f, 0.5f})
        {
            std::vector<Position> tried = BpcMeleeRingTry(
                valanar, hazards, n, turn * 2.0f * static_cast<float>(M_PI) / static_cast<float>(n), BPC_HIT_CLEARANCE);
            if (tried.size() > places.size())
            {
                places.swap(tried);
                crowded = true;
            }
            if (places.size() >= melee.size())
                break;
        }
    }

    std::vector<bool> used(places.size(), false);
    std::vector<bool> placed(melee.size(), false);
    size_t const rounds = std::min(places.size(), melee.size());
    for (size_t round = 0; round < rounds; ++round)
    {
        float best = std::numeric_limits<float>::max();
        size_t bi = 0;
        size_t bp = 0;
        for (size_t i = 0; i < melee.size(); ++i)
        {
            if (placed[i])
                continue;
            for (size_t p = 0; p < places.size(); ++p)
            {
                if (used[p])
                    continue;
                float const d = melee[i]->GetExactDist2d(places[p]);
                if (d < best)
                {
                    best = d;
                    bi = i;
                    bp = p;
                }
            }
        }
        placed[bi] = true;
        used[bp] = true;
        st.place[melee[bi]->GetGUID()] = places[bp];
    }

    // swap places while it shortens the runs (sum of squares): the greedy pick leaves the last bot a long way round
    auto run2 = [](Player* m, Position const& p)
    { return m->GetExactDistSq(p.GetPositionX(), p.GetPositionY(), m->GetPositionZ()); };
    for (uint32 pass = 0; pass < 8; ++pass)
    {
        bool improved = false;
        for (auto a = st.place.begin(); a != st.place.end(); ++a)
        {
            for (auto b = std::next(a); b != st.place.end(); ++b)
            {
                Player* ma = ObjectAccessor::FindPlayer(a->first);
                Player* mb = ObjectAccessor::FindPlayer(b->first);
                if (!ma || !mb)
                    continue;
                if (run2(ma, b->second) + run2(mb, a->second) + 0.01f < run2(ma, a->second) + run2(mb, b->second))
                {
                    std::swap(a->second, b->second);
                    improved = true;
                }
            }
        }
        if (!improved)
            break;
    }

    LOG_INFO("playerbots", "[BPC402] melee places: {}/{} near hazards {}{}", places.size(), melee.size(),
             hazards.size(), crowded ? " crowded" : "");
}

// this melee bot's place for the current cast, nullptr when it has none
Position const* BpcMeleeCastPlace(Player* bot, Group* group, Unit* valanar)
{
    auto& st = IcecrownHelpers::IccState(bot->GetInstanceId()).bpcMeleeCast;
    if (!st.builtAt || getMSTimeDiff(st.builtAt, getMSTime()) > BPC_MELEE_CAST_MS ||
        st.anchor.GetExactDist2d(valanar) > BPC_CAST_TOLERANCE * 2.0f)
        BpcBuildMeleeCast(bot, group, valanar, st);

    auto it = st.place.find(bot->GetGUID());
    return it != st.place.end() ? &it->second : nullptr;
}

// 25, during the cast: a point out of the vortex (36+ yards from Valanar) on the bot's own side, 15 yards clear of
// tanks inside the vortex.
enum class BpcCastOut
{
    Stay,
    Move,
    NoPoint
};

BpcCastOut BpcCastOutPoint(Player* bot, Group* group, Unit* valanar, Position& out)
{
    std::vector<Position> const tanks =
        BpcCastHazards(bot, group, valanar, false, BPC_VORTEX_RADIUS + BPC_CAST_TOLERANCE);
    Position const here(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    float const dist = bot->GetExactDist2d(valanar);
    if (dist >= BPC_CAST_OUT_RING - BPC_CAST_TOLERANCE &&
        BpcClearOf(tanks, here, BPC_HIT_CLEARANCE - BPC_CAST_TOLERANCE))
        return BpcCastOut::Stay;

    float const own = dist > 1.0f ? std::atan2(bot->GetPositionY() - valanar->GetPositionY(),
                                               bot->GetPositionX() - valanar->GetPositionX())
                                  : BpcAngleToCenter(valanar) + static_cast<float>(M_PI);
    float const r0 = std::max(BPC_CAST_OUT_RING, dist);
    float const deg = static_cast<float>(M_PI) / 180.0f;
    for (float const extra : {0.0f, 6.0f, 12.0f})
    {
        for (float const turn : {0.0f, 20.0f, -20.0f, 40.0f, -40.0f, 60.0f, -60.0f, 90.0f, -90.0f})
        {
            float const a = own + turn * deg;
            Position p;
            if (BpcCheckPlace(valanar, valanar->GetPositionX() + (r0 + extra) * std::cos(a),
                              valanar->GetPositionY() + (r0 + extra) * std::sin(a), p) &&
                BpcClearOf(tanks, p, BPC_HIT_CLEARANCE))
            {
                out = p;
                return BpcCastOut::Move;
            }
        }
    }
    return BpcCastOut::NoPoint;
}
}  // namespace

bool IccBpcEmpoweredVortexAction::MaintainRangedSpacing()
{
    // Ranged and healers keep apart from each other while Valanar is empowered. Until #402 a bot stepped 3 yards
    // away from ANY member closer than 12 yards, melee and tanks at the boss included, back into the 33-yard room
    // circle every tick: in 25 the raid does not fit that way and never stopped moving. Now melee and tanks are not
    // counted; in 25 every ranged/healer bot has a fixed place (BpcRangedSlot); in 10 a bot steps off only when a
    // ranged/healer member comes closer than 10 yards (12 during the cast), so bots no longer dance at 11-12.
    static float const MOVE_INCREMENT = 3.0f;
    static float const IDLE_TRIGGER_DIST = 10.0f;

    if (!BpcIsSpreadRole(bot, bot->GetMap()->Is25ManRaid()))
        return false;

    Unit* valanar = AI_VALUE2(Unit*, "find target", "prince valanar");
    if (!valanar)
        return false;

    Group* group = bot->GetGroup();
    if (!group)
        return false;

    // Emergency: if bot is currently inside a vortex danger zone, flee directly away
    std::list<Creature*> vortexList;
    bot->GetCreatureListWithEntryInGrid(vortexList, NPC_SHOCK_VORTEX, 100.0f);
    for (Creature* vortex : vortexList)
    {
        if (!vortex || !vortex->IsAlive())
            continue;
        if (bot->GetExactDist2d(vortex) < BPC_VORTEX_AVOID_DIST)
        {
            float dx = bot->GetPositionX() - vortex->GetPositionX();
            float dy = bot->GetPositionY() - vortex->GetPositionY();
            float len = std::sqrt(dx * dx + dy * dy);
            if (len < 0.001f) { dx = 1.0f; dy = 0.0f; }
            else { dx /= len; dy /= len; }
            float moveX = bot->GetPositionX() + dx * MOVE_INCREMENT;
            float moveY = bot->GetPositionY() + dy * MOVE_INCREMENT;
            MoveTo(bot->GetMapId(), moveX, moveY, bot->GetPositionZ(), false, false, false, true,
                   MovementPriority::MOVEMENT_COMBAT);
            return true;
        }
    }

    if (bot->GetMap()->Is25ManRaid())
    {
        if (Position const* slot = BpcRangedSlot(bot, group, valanar))
        {
            float const dist = bot->GetExactDist2d(slot);
            if (dist <= BPC_SLOT_TOLERANCE)
                return false;

            auto& logTimers = IcecrownHelpers::IccState(bot->GetInstanceId()).bpcSpreadLockTimers;
            uint32 const now = getMSTime();
            auto lt = logTimers.find(bot->GetGUID());
            if (lt == logTimers.end() || getMSTimeDiff(lt->second, now) >= 3000)
            {
                logTimers[bot->GetGUID()] = now;
                LOG_INFO("playerbots", "[BPC402] {} goes to place, {:.1f} away, {:.0f} from valanar", bot->GetName(),
                         dist, slot->GetExactDist2d(valanar));
            }
            return MoveTo(bot->GetMapId(), slot->GetPositionX(), slot->GetPositionY(), slot->GetPositionZ(), false,
                          false, false, true, MovementPriority::MOVEMENT_COMBAT);
        }
    }

    float nearestDist = 0.0f;
    float moveX = 0.0f;
    float moveY = 0.0f;
    if (!BpcStepOffRangedPeers(bot, group, IDLE_TRIGGER_DIST, MOVE_INCREMENT, nearestDist, moveX, moveY))
        return false;

    float const moveZ = bot->GetPositionZ();
    if (bot->IsWithinLOS(moveX, moveY, moveZ))
        MoveTo(bot->GetMapId(), moveX, moveY, moveZ, false, false, false, true, MovementPriority::MOVEMENT_COMBAT);

    return false;
}

bool IccBpcEmpoweredVortexAction::HandleEmpoweredVortexSpread()
{
    // bpcSpreadLockTimers is only a per-bot throttle of the [BPC402] log line
    auto& logTimers = IcecrownHelpers::IccState(bot->GetInstanceId()).bpcSpreadLockTimers;
    static uint32 const LOG_THROTTLE_MS = 3000;
    static float const MOVE_INCREMENT = 4.0f;

    if (PlayerbotAI::IsTank(bot))
        return false;

    Unit* valanar = AI_VALUE2(Unit*, "find target", "prince valanar");
    if (!valanar)
        return false;

    uint32 const now = getMSTime();
    for (auto it = logTimers.begin(); it != logTimers.end();)
    {
        if (getMSTimeDiff(it->second, now) >= LOG_THROTTLE_MS)
            it = logTimers.erase(it);
        else
            ++it;
    }

    auto logOnce = [&](char const* what, float value)
    {
        if (logTimers.find(bot->GetGUID()) != logTimers.end())
            return;
        logTimers[bot->GetGUID()] = now;
        LOG_INFO("playerbots", "[BPC402] {} {} {:.1f}", bot->GetName(), what, value);
    };

    // A bot already inside a vortex zone leaves it (the zone is a little wider than the damage, 12.5 vs 12).
    std::list<Creature*> vortexList;
    bot->GetCreatureListWithEntryInGrid(vortexList, NPC_SHOCK_VORTEX, 100.0f);

    for (Creature* vortex : vortexList)
    {
        if (!vortex || !vortex->IsAlive())
            continue;
        float const vortexDist = bot->GetExactDist2d(vortex);
        if (vortexDist < BPC_VORTEX_AVOID_DIST)
        {
            float dx = bot->GetPositionX() - vortex->GetPositionX();
            float dy = bot->GetPositionY() - vortex->GetPositionY();
            float len = std::sqrt(dx * dx + dy * dy);
            if (len < 0.001f) { dx = 1.0f; dy = 0.0f; }
            else { dx /= len; dy /= len; }
            float moveX = bot->GetPositionX() + dx * MOVE_INCREMENT;
            float moveY = bot->GetPositionY() + dy * MOVE_INCREMENT;
            logOnce("flees vortex, distance", vortexDist);
            MoveTo(bot->GetMapId(), moveX, moveY, bot->GetPositionZ(), false, false, false, true,
                   MovementPriority::MOVEMENT_COMBAT);
            return true;
        }
    }

    Group* group = bot->GetGroup();
    if (!group)
        return false;

    // Melee in 10: its own place on the ring around Valanar for the cast, then the attack brings it back. It used to
    // step off every member closer than 12 yards, ranged and tanks too, wherever that led (#402). Without a place it
    // stays. Melee in 25 hold places out of the vortex and leave it like the ranged below.
    if (!BpcIsSpreadRole(bot, bot->GetMap()->Is25ManRaid()))
    {
        Position const* place = BpcMeleeCastPlace(bot, group, valanar);
        if (!place)
        {
            logOnce("melee without ring place, stays", bot->GetExactDist2d(valanar));
            return false;
        }

        float const dist = bot->GetExactDist2d(place);
        if (dist <= BPC_CAST_TOLERANCE)
            return false;

        logOnce("melee to ring place, away", dist);
        MoveTo(bot->GetMapId(), place->GetPositionX(), place->GetPositionY(), place->GetPositionZ(), false, false,
               false, true, MovementPriority::MOVEMENT_COMBAT);
        return true;
    }

    // Ranged, healers and melee in 25 step out of the vortex for the cast (dps from 26 to 36 yards on their own
    // side, healers and melee on 36 mostly stay), so none of them is hit and throws the others; after the cast the
    // dps go back to their places (MaintainRangedSpacing). With 24 bots the 30-yard circle cannot hold everyone 12
    // yards apart.
    if (bot->GetMap()->Is25ManRaid())
    {
        Position out;
        BpcCastOut const res = BpcCastOutPoint(bot, group, valanar, out);
        if (res == BpcCastOut::Stay)
            return false;
        if (res == BpcCastOut::Move)
        {
            logOnce("steps out of vortex, from valanar", bot->GetExactDist2d(valanar));
            MoveTo(bot->GetMapId(), out.GetPositionX(), out.GetPositionY(), out.GetPositionZ(), false, false, false,
                   true, MovementPriority::MOVEMENT_COMBAT);
            return true;
        }
    }

    // 10 (and a 25 bot with no way out): stand still unless a ranged/healer member is closer than 12 yards, then a
    // step away from the ones that crowd it (#348 second report: no running across the hall).
    float nearestDist = 0.0f;
    float moveX = 0.0f;
    float moveY = 0.0f;
    if (!BpcStepOffRangedPeers(bot, group, BPC_SPREAD_DIST, MOVE_INCREMENT, nearestDist, moveX, moveY))
        return false;

    float const moveZ = bot->GetPositionZ();
    if (bot->IsWithinLOS(moveX, moveY, moveZ))
    {
        logOnce("steps off ranged, nearest", nearestDist);
        MoveTo(bot->GetMapId(), moveX, moveY, moveZ, false, false, false, true, MovementPriority::MOVEMENT_COMBAT);
    }

    return false;
}

bool IccBpcKineticBombAction::Execute(Event /*event*/)
{
    if (!PlayerbotAI::IsRangedDps(bot))
        return false;

    static float const MAX_HEIGHT_DIFF = 30.0f;
    static float const SAFE_HEIGHT_Z = 371.16473f;
    static float const TELEPORT_DOWN_Z = 367.16473f;

    // Fix bot stuck above arena
    if (bot->GetPositionZ() > SAFE_HEIGHT_Z)
    {
        bot->TeleportTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), TELEPORT_DOWN_Z,
                        bot->GetOrientation());
    }

    // Assign bombs 1-to-1 to nearest available ranged DPS
    Unit* assignedBomb = FindNearestBomb();
    if (!assignedBomb)
        return false;

    float const height = assignedBomb->GetPositionZ() - BPC_FLOOR_Z;
    if (AI_VALUE(Unit*, "current target") != assignedBomb || height >= MAX_HEIGHT_DIFF)
    {
        LOG_INFO("playerbots", "[BPC367] {} takes bomb {} distance {:.1f} height {:.1f}", bot->GetName(),
                 assignedBomb->GetGUID().GetCounter(), bot->GetExactDist2d(assignedBomb), height);

        bot->SetTarget(assignedBomb->GetGUID());
        bot->SetFacingToObject(assignedBomb);
        Attack(assignedBomb);
    }

    if (IccBpcIsBombLow(assignedBomb) && ShootBomb(assignedBomb))
        return true;

    return MoveUnderBomb(assignedBomb);
}

// Walks on the floor. A path to the bomb itself snaps to the balcony above and leads the bot out of the hall.
bool IccBpcKineticBombAction::MoveUnderBomb(Unit* bomb)
{
    static float const MAX_BOMB_DIST = 22.0f;
    static float const STAND_DIST = 18.0f;

    float const dist = bot->GetExactDist2d(bomb);
    if (dist <= MAX_BOMB_DIST)
        return false;

    float const scale = STAND_DIST / dist;
    float const moveX = bomb->GetPositionX() + (bot->GetPositionX() - bomb->GetPositionX()) * scale;
    float const moveY = bomb->GetPositionY() + (bot->GetPositionY() - bomb->GetPositionY()) * scale;
    return MoveTo(bot->GetMapId(), moveX, moveY, BPC_FLOOR_Z, false, false, false, false,
                  MovementPriority::MOVEMENT_COMBAT);
}

// Only a direct hit pushes the bomb up, and it falls from full height in under ten seconds, so instant and short
// casts go first.
bool IccBpcKineticBombAction::ShootBomb(Unit* bomb)
{
    static std::array<char const*, 17> const SHOTS = {
        "arcane shot", "chimera shot", "steady shot",                // hunter
        "ice lance", "fire blast", "scorch",                         // mage
        "shadowburn", "conflagrate", "searing pain", "shadow bolt",  // warlock
        "mind blast", "smite",                                       // priest
        "moonfire", "wrath",                                         // druid
        "earth shock", "flame shock", "lightning bolt"               // shaman
    };

    if (!bot->HasInArc(CAST_ANGLE_IN_FRONT, bomb))
        bot->SetFacingToObject(bomb);

    for (char const* shot : SHOTS)
    {
        if (botAI->CanCastSpell(shot, bomb) && botAI->CastSpell(shot, bomb))
            return true;
    }

    return false;
}

Unit* IccBpcKineticBombAction::FindNearestBomb()
{
    return IccBpcAssignedKineticBomb(botAI);
}

bool IccBpcBallOfFlameAction::Execute(Event /*event*/)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "prince taldaram");
    if (!boss)
        return false;

    Unit* ballOfFlameUnit = bot->FindNearestCreature(NPC_BALL_OF_FLAME, 100.0f);
    Unit* infernoFlameUnit = bot->FindNearestCreature(NPC_BALL_OF_INFERNO_FLAME, 100.0f);

    bool const hasBallOfFlame = ballOfFlameUnit && (ballOfFlameUnit->GetVictim() == bot);
    bool const hasInfernoFlame = infernoFlameUnit && (infernoFlameUnit->GetVictim() == bot);

    Difficulty const raidDiff = bot->GetRaidDifficulty();
    bool const is25Man = (raidDiff == RAID_DIFFICULTY_25MAN_NORMAL || raidDiff == RAID_DIFFICULTY_25MAN_HEROIC);

    float infernoDist = infernoFlameUnit ? infernoFlameUnit->GetDistance2d(boss) : 0.0f;
    // Soak logic: move non-targeted bot toward Ball of Inferno Flame to absorb it.
    // Disabled on 25-player: Empowered Flame hits ~73k and kills anyone who isn't
    // the original target — soaking is suicidal at that damage level.
    // Only melee already next to the ball soak it: it is fast and gone in under a second, so healers and
    // ranged 30-40 yards away never reached it and only ran into the raid stack (a Shadow Prison stack per
    // step on heroic).
    static float const SOAK_REACH = 12.0f;
    if (!is25Man && infernoFlameUnit && infernoDist > 2.0f && infernoDist <= 10.0f && !hasInfernoFlame &&
        botAI->IsMelee(bot) && bot->GetExactDist2d(infernoFlameUnit) <= SOAK_REACH)
    {
        if (!PlayerbotAI::IsTank(bot) && infernoFlameUnit->GetVictim() != bot)
        {
            float flameX = infernoFlameUnit->GetPositionX();
            float flameY = infernoFlameUnit->GetPositionY();
            float botX = bot->GetPositionX();
            float botY = bot->GetPositionY();

            // Calculate direction vector
            float dx = flameX - botX;
            float dy = flameY - botY;
            float distance = std::sqrt(dx * dx + dy * dy);

            // Normalize and scale to 5 units (or remaining distance if less than 5)
            float step = std::min(5.0f, distance);
            if (distance > 0.001f)
            {
                dx = dx / distance * step;
                dy = dy / distance * step;
            }

            // Calculate intermediate position
            float newX = botX + dx;
            float newY = botY + dy;

            MoveTo(infernoFlameUnit->GetMapId(), newX, newY, bot->GetPositionZ(), false, false, false, true,
                   MovementPriority::MOVEMENT_COMBAT);
        }
    }

    // If victim of ball of flame, run away from party.
    // Room boundary: keep within 33 yards of center so bots never exit the BPC room —
    // a bot overshooting the entrance can pull Taldaram out of IsInBoundary → boss evade → raid reset.
    if (hasBallOfFlame || hasInfernoFlame)
    {
        static float const SAFE_DIST = 15.0f;
        static float const BPC_FLEE_ROOM_RADIUS = 33.0f;
        GuidVector members = AI_VALUE(GuidVector, "group members");
        for (auto const& memberGuid : members)
        {
            Unit* member = botAI->GetUnit(memberGuid);
            if (!member || !member->IsAlive() || member == bot)
                continue;
            float dist = bot->GetExactDist2d(member);
            if (dist < SAFE_DIST)
            {
                float dx = bot->GetPositionX() - member->GetPositionX();
                float dy = bot->GetPositionY() - member->GetPositionY();
                float len = std::sqrt(dx * dx + dy * dy);
                if (len < 0.001f)
                    continue;
                dx /= len;
                dy /= len;
                float moveX = bot->GetPositionX() + dx * (SAFE_DIST - dist + 1.0f);
                float moveY = bot->GetPositionY() + dy * (SAFE_DIST - dist + 1.0f);

                // Clamp to room boundary
                float const cx = ICC_BPC_CENTER_POSITION.GetPositionX();
                float const cy = ICC_BPC_CENTER_POSITION.GetPositionY();
                float ddx = moveX - cx, ddy = moveY - cy;
                float dFromCenter = std::sqrt(ddx * ddx + ddy * ddy);
                if (dFromCenter > BPC_FLEE_ROOM_RADIUS)
                {
                    float scale = BPC_FLEE_ROOM_RADIUS / dFromCenter;
                    moveX = cx + ddx * scale;
                    moveY = cy + ddy * scale;
                }

                float moveZ = bot->GetPositionZ();
                if (bot->IsWithinLOS(moveX, moveY, moveZ))
                {
                    MoveTo(bot->GetMapId(), moveX, moveY, moveZ, false, false, false, true,
                           MovementPriority::MOVEMENT_FORCED);
                }
            }
        }

        return false;
    }

    // Someone else is chased: the ball explodes on its target (Flames, 15 yards), so everyone but a
    // soaking melee steps away from the chased player, not from the ball.
    Unit* chasingBall = nullptr;
    Unit* chased = IccBpcBallOfFlameVictim(bot, &chasingBall);
    if (!chased || chased == bot || !chasingBall)
        return false;

    bool const soaking = !is25Man && chasingBall->GetEntry() == NPC_BALL_OF_INFERNO_FLAME && botAI->IsMelee(bot) &&
                         bot->GetExactDist2d(chasingBall) <= SOAK_REACH;
    if (soaking)
        return false;

    static float const FLAMES_CLEAR_DIST = 17.0f;
    static float const STEP = 5.0f;
    static float const ROOM_RADIUS = 33.0f;
    float const dist = bot->GetExactDist2d(chased);
    if (dist >= FLAMES_CLEAR_DIST)
        return false;

    float dx = bot->GetPositionX() - chased->GetPositionX();
    float dy = bot->GetPositionY() - chased->GetPositionY();
    float const len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.001f)
    {
        dx = 1.0f;
        dy = 0.0f;
    }
    else
    {
        dx /= len;
        dy /= len;
    }

    float const step = std::min(STEP, FLAMES_CLEAR_DIST - dist + 1.0f);
    float moveX = bot->GetPositionX() + dx * step;
    float moveY = bot->GetPositionY() + dy * step;

    float const cx = ICC_BPC_CENTER_POSITION.GetPositionX();
    float const cy = ICC_BPC_CENTER_POSITION.GetPositionY();
    float const ddx = moveX - cx;
    float const ddy = moveY - cy;
    float const dFromCenter = std::sqrt(ddx * ddx + ddy * ddy);
    if (dFromCenter > ROOM_RADIUS)
    {
        moveX = cx + ddx * (ROOM_RADIUS / dFromCenter);
        moveY = cy + ddy * (ROOM_RADIUS / dFromCenter);
    }

    float const moveZ = bot->GetPositionZ();
    if (bot->IsWithinLOS(moveX, moveY, moveZ))
        MoveTo(bot->GetMapId(), moveX, moveY, moveZ, false, false, false, true, MovementPriority::MOVEMENT_COMBAT);

    return false;
}
