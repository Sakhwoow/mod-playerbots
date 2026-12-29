/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <mutex>
#include <unordered_map>

#include "GenericSpellActions.h"
#include "SpellHistory.h"
#include "ICCActions.h"
#include "ICCScripts.h"
#include "ICCTriggers.h"
#include "Multiplier.h"
#include "NearestNpcsValue.h"
#include "ObjectAccessor.h"
#include "Playerbots.h"
#include "RtiValue.h"
#include "Vehicle.h"

// Phase 1 fixed spots (#317): one [LK317] line per bot when the boss leaves or returns to the spot. Map threads can
// update bots in parallel, hence the lock; the map only grows with bots that ever fought the Lich King.
static void LogLkPhase1SpotState(Player* bot, char const* role, bool offSpot, float bossToSpot)
{
    static std::mutex lock;
    static std::unordered_map<ObjectGuid, bool> lastOffSpot;
    {
        std::lock_guard<std::mutex> guard(lock);
        auto const [it, inserted] = lastOffSpot.try_emplace(bot->GetGUID(), offSpot);
        if (inserted ? !offSpot : it->second == offSpot)
            return;
        it->second = offSpot;
    }

    LOG_INFO("playerbots", "[LK317] phase1 {} instance={} bot={} off_spot={} boss_to_spot={:.1f}", role,
             bot->GetInstanceId(), bot->GetName(), offSpot, bossToSpot);
}

static bool IsLkShambling(uint32 entry)
{
    return entry == NPC_SHAMBLING_HORROR1 || entry == NPC_SHAMBLING_HORROR2 ||
           entry == NPC_SHAMBLING_HORROR3 || entry == NPC_SHAMBLING_HORROR4;
}

static bool IsLkRagingSpirit(uint32 entry)
{
    return entry == NPC_RAGING_SPIRIT1 || entry == NPC_RAGING_SPIRIT2 ||
           entry == NPC_RAGING_SPIRIT3 || entry == NPC_RAGING_SPIRIT4;
}

static bool IsLkValkyr(Unit* unit)
{
    if (!unit)
        return false;

    uint32 const entry = unit->GetEntry();
    return entry == NPC_VALKYR_SHADOWGUARD1 || entry == NPC_VALKYR_SHADOWGUARD2 ||
           entry == NPC_VALKYR_SHADOWGUARD3 || entry == NPC_VALKYR_SHADOWGUARD4;
}

static bool IsLkVileSpirit(Unit* unit)
{
    if (!unit)
        return false;

    uint32 const entry = unit->GetEntry();
    return entry == NPC_VILE_SPIRIT1 || entry == NPC_VILE_SPIRIT2 ||
           entry == NPC_VILE_SPIRIT3 || entry == NPC_VILE_SPIRIT4;
}

static bool IsLkWickedSpirit(uint32 entry)
{
    return entry == NPC_WICKED_SPIRIT1 || entry == NPC_WICKED_SPIRIT2 ||
           entry == NPC_WICKED_SPIRIT3 || entry == NPC_WICKED_SPIRIT4;
}

static bool IsIceSphere(uint32 entry)
{
    return entry == NPC_ICE_SPHERE1 || entry == NPC_ICE_SPHERE2 ||
           entry == NPC_ICE_SPHERE3 || entry == NPC_ICE_SPHERE4;
}

static bool IsLkCollectibleAdd(Unit* unit)
{
    if (!unit || !unit->IsAlive())
        return false;

    uint32 const entry = unit->GetEntry();
    return IsLkShambling(entry) || IsLkRagingSpirit(entry) ||
           entry == NPC_DRUDGE_GHOUL1 || entry == NPC_DRUDGE_GHOUL2 ||
           entry == NPC_DRUDGE_GHOUL3 || entry == NPC_DRUDGE_GHOUL4;
}

static bool IsHeroicLk(Difficulty diff)
{
    return diff == RAID_DIFFICULTY_10MAN_HEROIC || diff == RAID_DIFFICULTY_25MAN_HEROIC;
}

// The outer ring (frost positions, 57-63 yd from the centre) exists only during Remorseless Winter and shatters
// 5 s after the Quake hit. Outside Winter no destination may lie past this radius.
static constexpr float LK_PLATFORM_SAFE_RADIUS = 46.0f;

static float DistToLkCenter2d(float x, float y)
{
    return std::hypot(x - ICC_LICH_KING_CENTER_POSITION.GetPositionX(),
                      y - ICC_LICH_KING_CENTER_POSITION.GetPositionY());
}

// Phase transition diagnostics (#381): a player saw one pull without any damage from the Lich King at the
// transition (no Remorseless Winter) and the next pull with it. The module log cannot tell whether the boss reached
// the centre, whether the Winter cast started or failed, and what state the boss was in. One [LK381] line per change
// of the boss state (and at most every 5 s while it lasts), only around the 70 % and 40 % thresholds and while the
// boss is passive, in Winter or casting the Quake. Behaviour is not changed.
static void LogLkTransition381(Player* bot, Unit* boss)
{
    if (!bot || !boss || !boss->IsInCombat())
        return;

    Creature const* creature = boss->ToCreature();
    bool const passive = creature && creature->HasReactState(REACT_PASSIVE);
    bool const castingWinter = IccBossCastingRemorselessWinter(boss);
    bool const hasWinter = IccBossHasRemorselessWinter(boss);
    bool const castingQuake = boss->HasUnitState(UNIT_STATE_CASTING) && boss->FindCurrentSpellBySpellId(SPELL_QUAKE);
    float const hp = boss->GetHealthPct();
    bool const nearThreshold = (hp <= 72.0f && hp >= 68.0f) || (hp <= 42.0f && hp >= 38.0f);

    if (!passive && !hasWinter && !castingQuake && !nearThreshold)
        return;

    uint32 genericSpell = 0;
    if (Spell const* spell = boss->GetCurrentSpell(CURRENT_GENERIC_SPELL))
        genericSpell = spell->GetSpellInfo()->Id;
    uint32 channeledSpell = 0;
    if (Spell const* spell = boss->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        channeledSpell = spell->GetSpellInfo()->Id;

    bool const stunned = boss->HasUnitState(UNIT_STATE_STUNNED);
    bool const rooted = boss->HasUnitState(UNIT_STATE_ROOT);
    bool const pacified = boss->HasUnitFlag(UNIT_FLAG_PACIFIED);
    bool const silenced = boss->HasUnitFlag(UNIT_FLAG_SILENCED);
    bool const hasVictim = boss->GetVictim() != nullptr;
    bool const moving = boss->isMoving();
    bool const casting = boss->HasUnitState(UNIT_STATE_CASTING);
    int const bossDist = int(DistToLkCenter2d(boss->GetPositionX(), boss->GetPositionY()) / 5.0f) * 5;

    uint64 key = 0;
    key |= uint64(passive) << 0;
    key |= uint64(castingWinter) << 1;
    key |= uint64(hasWinter) << 2;
    key |= uint64(castingQuake) << 3;
    key |= uint64(stunned) << 4;
    key |= uint64(rooted) << 5;
    key |= uint64(pacified) << 6;
    key |= uint64(silenced) << 7;
    key |= uint64(hasVictim) << 8;
    key |= uint64(moving) << 9;
    key |= uint64(casting) << 10;
    key |= uint64(bossDist / 5) << 11;
    key ^= uint64(genericSpell) << 24;
    key ^= uint64(channeledSpell) << 44;

    static std::mutex lock;
    static std::unordered_map<ObjectGuid, std::pair<uint64, uint32>> last;
    uint32 const now = getMSTime();
    {
        std::lock_guard<std::mutex> guard(lock);
        auto const [it, inserted] = last.try_emplace(boss->GetGUID(), std::make_pair(key, now));
        if (!inserted)
        {
            if (it->second.first == key && getMSTimeDiff(it->second.second, now) < 5000)
                return;
            it->second = {key, now};
        }
    }

    uint32 inside = 0;
    uint32 outside = 0;
    if (Group* group = bot->GetGroup())
    {
        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
        {
            Player* member = itr->GetSource();
            if (!member || !member->IsAlive() || member->GetMapId() != boss->GetMapId())
                continue;

            if (DistToLkCenter2d(member->GetPositionX(), member->GetPositionY()) > LK_PLATFORM_SAFE_RADIUS)
                ++outside;
            else
                ++inside;
        }
    }

    LOG_INFO("playerbots",
             "[LK381] instance={} hp={:.1f} passive={} winter_cast={} winter_any={} quake_cast={} casting={} "
             "generic_spell={} channeled_spell={} moving={} victim={} stunned={} rooted={} pacified={} silenced={} "
             "boss_center_dist={} group_inside={} group_outside={}",
             boss->GetMap()->GetInstanceId(), hp, passive, castingWinter, hasWinter, castingQuake, casting,
             genericSpell, channeledSpell, moving, hasVictim, stunned, rooted, pacified, silenced, bossDist, inside,
             outside);
}

// Real reach of a Defile puddle. The core script (spell_the_lich_king_defile::CorrectRange)
// only hits targets within 10 * object scale of the puddle, and every tick of
// Defile Grow (72756 and the heroic variants) raises the scale by 10% / 5%.
// So the exact radius is 10 * current scale, for every difficulty. The old estimate
// (6 + stacks * 1.4 or 0.95) was 1.5-4 yd smaller, so bots treated the puddle edge
// as safe ground (#223).
static float GetDefileEffectiveRadius(Unit const* defile, Difficulty /*diff*/)
{
    static constexpr float BASE_RADIUS = 10.0f;

    float const scale = defile->GetFloatValue(OBJECT_FIELD_SCALE_X);
    return BASE_RADIUS * std::max(scale, 1.0f);
}

// Compute the centroid of alive group members for a stable reference point.
// Unlike a single reference player, the centroid barely shifts when one
// player dies, preventing the raid from oscillating between positions.
static Position ComputeGroupCentroid(Player* bot)
{
    Group* group = bot->GetGroup();
    if (!group)
        return Position(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());

    float sumX = 0.0f;
    float sumY = 0.0f;
    int count = 0;

    for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
    {
        Player* member = itr->GetSource();
        if (!member || !member->IsAlive() || !member->IsInWorld())
            continue;

        sumX += member->GetPositionX();
        sumY += member->GetPositionY();
        ++count;
    }

    if (count == 0)
        return Position(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());

    return Position(sumX / count, sumY / count, bot->GetPositionZ());
}

static Position const& SelectClosestOf3(Position const& ref, Position const& p1, Position const& p2, Position const& p3)
{
    float const dx1 = ref.GetPositionX() - p1.GetPositionX();
    float const dy1 = ref.GetPositionY() - p1.GetPositionY();
    float const d1 = dx1 * dx1 + dy1 * dy1;

    float const dx2 = ref.GetPositionX() - p2.GetPositionX();
    float const dy2 = ref.GetPositionY() - p2.GetPositionY();
    float const d2 = dx2 * dx2 + dy2 * dy2;

    float const dx3 = ref.GetPositionX() - p3.GetPositionX();
    float const dy3 = ref.GetPositionY() - p3.GetPositionY();
    float const d3 = dx3 * dx3 + dy3 * dy3;

    if (d2 < d1 && d2 < d3)
        return p2;
    if (d3 < d1 && d3 < d2)
        return p3;
    return p1;
}

// AoE taunt — returns true if a spell was cast
static bool CastAoeTaunt(PlayerbotAI* botAI, Player* bot)
{
    switch (bot->getClass())
    {
        case CLASS_WARRIOR:
            if (botAI->CastSpell("challenging shout", bot))
                return true;
            break;
        case CLASS_DRUID:
            if (botAI->CastSpell("challenging roar", bot))
                return true;
            break;
        default:
            break;
    }
    return false;
}

// Soul Reaper (69409): tank has 5 s to pop a defensive CD or take 50% max HP.
// Called as a side-effect — does not return true so movement logic still runs.
static void HandleSoulReaper(PlayerbotAI* botAI, Player* bot)
{
    if (!botAI->IsTank(bot) || !bot->HasAura(SPELL_SOUL_REAPER))
        return;

    switch (bot->getClass())
    {
        case CLASS_WARRIOR:
            if (!botAI->CastSpell("shield wall", bot))
                botAI->CastSpell("last stand", bot);
            break;
        case CLASS_DRUID:
            botAI->CastSpell("survival instincts", bot);
            break;
        case CLASS_PALADIN:
            botAI->CastSpell("divine protection", bot);
            break;
        case CLASS_DEATH_KNIGHT:
            botAI->CastSpell("icebound fortitude", bot);
            break;
        default:
            break;
    }
}

bool IccLichKingShadowTrapAction::Execute(Event /*event*/)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "the lich king");
    if (!boss || !PlayerbotAI::IsTank(bot))
        return false;

    Difficulty const diff = bot->GetRaidDifficulty();

    if (sPlayerbotAIConfig.EnableICCBuffs && boss->IsInCombat() && IsHeroicLk(diff))
        IccApplyHeroicBuffToMember(bot, true, false);

    static constexpr float CIRCLE_RADIUS = 20.0f;
    static constexpr float SAFE_DISTANCE = 12.0f;
    static constexpr float SEARCH_DISTANCE = SAFE_DISTANCE + 5.0f;
    static constexpr int TEST_POSITIONS = 16;
    static constexpr float ANGLE_STEP = 2.0f * float(M_PI) / TEST_POSITIONS;

    float const centerX = ICC_LICH_KING_ASSISTHC_POSITION.GetPositionX();
    float const centerY = ICC_LICH_KING_ASSISTHC_POSITION.GetPositionY();
    float const centerZ = ICC_LICH_KING_ASSISTHC_POSITION.GetPositionZ();

    // Collect shadow traps within search range
    GuidVector const npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    std::vector<Unit*> nearbyTraps;

    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || unit->GetEntry() != NPC_SHADOW_TRAP)
            continue;

        if (bot->GetDistance(unit) < SEARCH_DISTANCE)
            nearbyTraps.push_back(unit);
    }

    if (nearbyTraps.empty())
        return false;

    // Check whether the current position is already safe
    auto isSafePosition = [&](float x, float y) -> bool
    {
        for (Unit const* trap : nearbyTraps)
        {
            if (trap->GetDistance2d(x, y) < SAFE_DISTANCE)
                return false;
        }
        return true;
    };

    if (isSafePosition(bot->GetPositionX(), bot->GetPositionY()))
        return false;

    // Walk clockwise around the centre circle to find the nearest safe spot
    float const currentAngle = std::atan2(bot->GetPositionY() - centerY, bot->GetPositionX() - centerX);

    for (int i = 1; i <= TEST_POSITIONS + 1; ++i)
    {
        // Last iteration tests the diametrically opposite point as a fallback
        float const testAngle = (i <= TEST_POSITIONS)
            ? currentAngle - ANGLE_STEP * i
            : currentAngle + float(M_PI);

        float testX = centerX + std::cos(testAngle) * CIRCLE_RADIUS;
        float testY = centerY + std::sin(testAngle) * CIRCLE_RADIUS;
        float testZ = centerZ;

        bot->UpdateAllowedPositionZ(testX, testY, testZ);

        if (!bot->IsWithinLOS(testX, testY, testZ))
            continue;

        if (!isSafePosition(testX, testY))
            continue;

        return MoveTo(bot->GetMapId(), testX, testY, testZ, false, false, false, true, MovementPriority::MOVEMENT_FORCED, true, false);
    }

    return false;
}

bool IccLichKingNecroticPlagueAction::Execute(Event /*event*/)
{
    if (!botAI->HasAura("Necrotic Plague", bot))
        return false;

    static constexpr float DELIVER_RANGE = 3.0f;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    // Prefer shamblings tanked by the assist tank so plague is delivered
    // to the correct add pile. Fall back to nearest if none qualify.
    Unit* closestHorror = nullptr;
    float minDist = 150.0f;
    Unit* fallbackHorror = nullptr;
    float fallbackDist = 150.0f;

    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;

        if (!IsLkShambling(unit->GetEntry()))
            continue;

        float const dist = bot->GetDistance(unit);

        Unit* victim = unit->GetVictim();
        if (victim && PlayerbotAI::IsAssistTank(victim->ToPlayer()))
        {
            if (dist < minDist)
            {
                minDist = dist;
                closestHorror = unit;
            }
        }
        else if (dist < fallbackDist)
        {
            fallbackDist = dist;
            fallbackHorror = unit;
        }
    }

    if (!closestHorror)
    {
        closestHorror = fallbackHorror;
        minDist = fallbackDist;
    }

    // No alive Horror — stop moving so healers can dispel immediately.
    // Keeping the plague active with no valid target risks a raid wipe.
    if (!closestHorror)
    {
        bot->StopMoving();
        bot->AttackStop();
        bot->SetTarget(ObjectGuid::Empty);
        return true;
    }

    // Already in delivery range — hold position for dispel
    if (minDist <= DELIVER_RANGE)
    {
        bot->StopMoving();
        return true;
    }

    // Move toward the Horror, suppressing combat so we don't get sidetracked
    bot->AttackStop();
    bot->SetTarget(ObjectGuid::Empty);

    // During winter (boss <= 71% HP) approach from behind the shambling to
    // avoid its frontal Shockwave.
    Unit* boss = AI_VALUE2(Unit*, "find target", "the lich king");
    bool const duringWinter = boss && !boss->HealthAbovePct(71);

    if (duringWinter)
    {
        Unit* victim = closestHorror->GetVictim();
        if (victim)
        {
            static constexpr float BEHIND_OFFSET = 2.0f;
            float const vecX = closestHorror->GetPositionX() - victim->GetPositionX();
            float const vecY = closestHorror->GetPositionY() - victim->GetPositionY();
            float const vecLen = std::hypot(vecX, vecY);

            if (vecLen > 0.1f)
            {
                float const dirX = vecX / vecLen;
                float const dirY = vecY / vecLen;

                // Try directly behind, then slight left/right arcs
                static constexpr std::array<float, 5> Arcs = {0.0f, 0.35f, -0.35f, 0.70f, -0.70f};

                for (float const arc : Arcs)
                {
                    float const cosA = std::cos(arc);
                    float const sinA = std::sin(arc);
                    float const rotX = dirX * cosA - dirY * sinA;
                    float const rotY = dirX * sinA + dirY * cosA;

                    float const destX = closestHorror->GetPositionX() + rotX * BEHIND_OFFSET;
                    float const destY = closestHorror->GetPositionY() + rotY * BEHIND_OFFSET;

                    if (bot->IsWithinLOS(destX, destY, closestHorror->GetPositionZ()))
                    {
                        return MoveTo(bot->GetMapId(), destX, destY, closestHorror->GetPositionZ(),
                                      false, false, false, false, MovementPriority::MOVEMENT_FORCED, true, false);
                    }
                }
            }
        }
    }

    return MoveTo(bot->GetMapId(), closestHorror->GetPositionX(), closestHorror->GetPositionY(),
                  closestHorror->GetPositionZ(), false, false, false, false, MovementPriority::MOVEMENT_FORCED, true, false);
}

bool IccLichKingWinterAction::Execute(Event /*event*/)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "the lich king");
    if (!boss)
        return false;

    Difficulty const diff = bot->GetRaidDifficulty();

    if (sPlayerbotAIConfig.EnableICCBuffs && boss->IsInCombat() && IsHeroicLk(diff))
        IccApplyHeroicBuffToMember(bot, true, true);

    // Speed boost to help escape the inward push
    if (bot->GetDistance2d(boss) < 35.0f && !bot->HasAura(SPELL_NITRO_BOOSTS))
        bot->AddAura(SPELL_NITRO_BOOSTS, bot);

    // Heroic: if more than 2 Raging Spirits are alive, kill the one with the
    // highest HP. Only the main tank does this to avoid simultaneous actions.
    if (PlayerbotAI::IsMainTank(bot) && IsHeroicLk(diff))
    {
        GuidVector const& heroicNpcs = AI_VALUE(GuidVector, "nearest hostile npcs");
        std::vector<Unit*> spirits;

        for (ObjectGuid const& guid : heroicNpcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive())
                continue;

            if (IsLkRagingSpirit(unit->GetEntry()))
                spirits.push_back(unit);
        }

        if (spirits.size() > 2)
        {
            Unit* killTarget = *std::max_element(spirits.begin(), spirits.end(),
                [](Unit const* a, Unit const* b) { return a->GetHealth() < b->GetHealth(); });
            bot->Kill(bot, killTarget);
        }
    }

    // Skull marking during Remorseless Winter.
    // Priority: Shambling Horror > Raging Spirit (both on MT within 10 yd).
    // Only re-mark when the current skull target is dead/gone.
    if (Group* group = bot->GetGroup())
    {
        static constexpr float MARK_RANGE = 10.0f;

        Unit* currentSkull = botAI->GetUnit(group->GetTargetIcon(RtiTargetValue::skullIndex));
        bool const currentValid = currentSkull && currentSkull->IsAlive() && (IsLkShambling(currentSkull->GetEntry()) || IsLkRagingSpirit(currentSkull->GetEntry()));

        if (!currentValid)
        {
            Unit* mainTank = AI_VALUE(Unit*, "main tank");
            GuidVector const& winterNpcs = AI_VALUE(GuidVector, "nearest hostile npcs");

            Unit* bestShambling = nullptr;
            Unit* bestSpirit    = nullptr;

            for (ObjectGuid const& guid : winterNpcs)
            {
                Unit* unit = botAI->GetUnit(guid);
                if (!unit || !unit->IsAlive())
                    continue;

                if (!mainTank || unit->GetVictim() != mainTank)
                    continue;

                if (mainTank->GetDistance(unit) > MARK_RANGE)
                    continue;

                uint32 const entry = unit->GetEntry();
                if (!bestShambling && IsLkShambling(entry))
                    bestShambling = unit;
                else if (!bestSpirit && IsLkRagingSpirit(entry))
                    bestSpirit = unit;

                if (bestShambling)
                    break;
            }

            Unit* markTarget = bestShambling ? bestShambling : bestSpirit;

            if (markTarget)
                group->SetTargetIcon(RtiTargetValue::skullIndex, bot->GetGUID(), markTarget->GetGUID());
            else if (!group->GetTargetIcon(RtiTargetValue::skullIndex).IsEmpty())
                group->SetTargetIcon(RtiTargetValue::skullIndex, bot->GetGUID(), ObjectGuid::Empty);
        }
    }

    // Teleport back onto the platform if the engine pushed us through
    FixPlatformPosition();

    // Staging during Remorseless Winter cast: non-tanks converge on ONE shared
    // safe vile spirit anchor and hold for 4s before falling through to the
    // final-spot logic. The chosen anchor is locked-in on first detection of
    // the cast so all bots agree even if defile state shifts mid-cast.
    // Among safe slots VILE_SPIRIT1 and VILE_SPIRIT3, picks
    // the one closest to the group centroid; VILE_SPIRIT2 is fallback only.
    auto& s_winterStage = IcecrownHelpers::IccState(boss->GetInstanceId()).winterStage;
    ObjectGuid const winterKey = boss->GetGUID();

    bool const bossCastingWinter = IccBossCastingRemorselessWinter(boss);

    static constexpr uint32 STAGE_DURATION_MS = 4000;

    // Enter staging block if boss is casting Winter OR a staging entry exists
    // that hasn't yet expired. The cast ends before the aura applies, so we
    // can't rely on bossCastingWinter staying true for the full window.
    uint32 const now = getMSTime();
    auto winterIt = s_winterStage.find(winterKey);
    bool const stageActive = winterIt != s_winterStage.end() &&
                             getMSTimeDiff(winterIt->second.startMs, now) < STAGE_DURATION_MS;

    if (!PlayerbotAI::IsTank(bot) && (bossCastingWinter || stageActive))
    {
        if (winterIt == s_winterStage.end())
        {
            Position const* candidates[2] = {&ICC_LK_VILE_SPIRIT1_POSITION,
                                             &ICC_LK_VILE_SPIRIT3_POSITION};
            Position const centroid = ComputeGroupCentroid(bot);

            Position const* chosen = nullptr;
            float bestDist = std::numeric_limits<float>::max();
            for (Position const* slot : candidates)
            {
                if (!IsPositionSafeFromDefile(slot->GetPositionX(), slot->GetPositionY(),
                                              PLATFORM_Z, 3.0f))
                    continue;

                if (!IsPositionSafeFromShadowTraps(slot->GetPositionX(), slot->GetPositionY()))
                    continue;

                float const d = std::hypot(centroid.GetPositionX() - slot->GetPositionX(),
                                           centroid.GetPositionY() - slot->GetPositionY());
                if (d < bestDist)
                {
                    bestDist = d;
                    chosen = slot;
                }
            }

            if (!chosen &&
                IsPositionSafeFromDefile(ICC_LK_VILE_SPIRIT2_POSITION.GetPositionX(),
                                         ICC_LK_VILE_SPIRIT2_POSITION.GetPositionY(),
                                         PLATFORM_Z, 3.0f) &&
                IsPositionSafeFromShadowTraps(ICC_LK_VILE_SPIRIT2_POSITION.GetPositionX(),
                                              ICC_LK_VILE_SPIRIT2_POSITION.GetPositionY()))
                chosen = &ICC_LK_VILE_SPIRIT2_POSITION;

            winterIt = s_winterStage.emplace(winterKey, IcecrownHelpers::WinterStageState{now, chosen}).first;
        }

        uint32 const elapsed = getMSTimeDiff(winterIt->second.startMs, now);
        Position const* stagePos = winterIt->second.pos;

        if (stagePos && elapsed < STAGE_DURATION_MS)
        {
            static constexpr float STAGE_TOLERANCE = 3.0f;
            auto& s_stageInbound = IcecrownHelpers::IccState(bot->GetInstanceId()).winterStageInbound;
            ObjectGuid const stageKey = bot->GetGUID();
            float const dist = bot->GetDistance2d(stagePos->GetPositionX(), stagePos->GetPositionY());
            if (dist > STAGE_TOLERANCE)
            {
                if (!s_stageInbound[stageKey])
                {
                    bot->AttackStop();
                    bot->CastStop();
                    bot->SetTarget(ObjectGuid::Empty);
                    context->GetValue<Unit*>("current target")->Set(nullptr);
                    botAI->Reset();
                    s_stageInbound[stageKey] = true;
                }
                TryMoveToPosition(stagePos->GetPositionX(), stagePos->GetPositionY(), PLATFORM_Z, true);
            }
            else
            {
                s_stageInbound[stageKey] = false;
                bot->StopMoving();
            }
            return true;
        }
    }
    else if (!bossCastingWinter && !stageActive)
    {
        // Only clear when no staging window is active (timer expired AND not
        // re-casting). This keeps the staging entry alive across the brief
        // gap between cast end and aura application, and prevents tanks from
        // wiping the entry mid-staging (tanks always hit this branch).
        s_winterStage.erase(winterKey);
    }

    // Defile evacuation has absolute priority over everything else
    if (!IsPositionSafeFromDefile(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), 3.0f))
    {
        Position const& safePos = PlayerbotAI::IsTank(bot)
            ? *GetMainTankPosition()
            : *GetMainTankRangedPosition();

        TryMoveToPosition(safePos.GetPositionX(), safePos.GetPositionY(), PLATFORM_Z, true);
        return true;
    }

    // If any ice sphere is targeting this bot, move to the midpoint between the
    // melee and ranged frost positions
    if (!PlayerbotAI::IsTank(bot))
    {
        GuidVector const& sphereNpcs = AI_VALUE(GuidVector, "nearest hostile npcs");
        for (ObjectGuid const& guid : sphereNpcs)
        {
            Unit* sphere = botAI->GetUnit(guid);
            if (!sphere || !sphere->IsAlive() || !IsIceSphere(sphere->GetEntry()))
                continue;

            if (sphere->GetVictim() != bot)
                continue;

            Position const& meleePos  = *GetMainTankPosition();
            Position const& rangedPos = *GetMainTankRangedPosition();
            float const midX = (meleePos.GetPositionX() + rangedPos.GetPositionX()) * 0.5f;
            float const midY = (meleePos.GetPositionY() + rangedPos.GetPositionY()) * 0.5f;

            static constexpr float SPHERE_HOLD_TOLERANCE = 2.0f;
            if (bot->GetDistance2d(midX, midY) > SPHERE_HOLD_TOLERANCE)
                TryMoveToPosition(midX, midY, PLATFORM_Z, true);
            else
                bot->StopMoving();
            return false;
        }
    }

    ClearInvalidTarget();
    HandlePetManagement();
    HandleSoulReaper(botAI, bot);

    if (PlayerbotAI::IsTank(bot))
        HandleTankPositioning();
    else if (!PlayerbotAI::IsRanged(bot))
    {
        // Non-tank melee:
        //   - MT at the frost anchor with an add (shambling/spirit) within
        //     5y of him: adds are in place, flank them.
        //   - Otherwise: wait at midpoint between melee and ranged anchors
        //     (the ice sphere hold spot), close enough to engage once adds
        //     settle, far enough not to eat frontals while MT drags them.
        // Never pulled to MT/melee anchor.
        Unit* mainTank = AI_VALUE(Unit*, "main tank");
        bool addNearTank = false;
        bool tankInPlace = false;

        if (mainTank && mainTank->IsAlive())
        {
            static constexpr float TANK_IN_PLACE_RANGE = 10.0f;
            Position const& frostPos = *GetMainTankPosition();
            tankInPlace = mainTank->GetDistance2d(frostPos.GetPositionX(),
                                                  frostPos.GetPositionY()) <= TANK_IN_PLACE_RANGE;

            GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
            for (ObjectGuid const& guid : npcs)
            {
                Unit* add = botAI->GetUnit(guid);
                if (!add || !add->IsAlive())
                    continue;
                if (!IsLkShambling(add->GetEntry()) && !IsLkRagingSpirit(add->GetEntry()))
                    continue;
                if (add->GetDistance2d(mainTank) <= 5.0f)
                {
                    addNearTank = true;
                    break;
                }
            }
        }

        if (addNearTank && tankInPlace)
            HandleMeleePositioning();
        else
        {
            Position const& meleePos  = *GetMainTankPosition();
            Position const& rangedPos = *GetMainTankRangedPosition();
            float const midX = (meleePos.GetPositionX() + rangedPos.GetPositionX()) * 0.5f;
            float const midY = (meleePos.GetPositionY() + rangedPos.GetPositionY()) * 0.5f;

            static constexpr float MID_TOLERANCE = 2.0f;
            if (bot->GetDistance2d(midX, midY) > MID_TOLERANCE)
                TryMoveToPosition(midX, midY, PLATFORM_Z, true);
            else
                bot->StopMoving();
            return false;
        }
    }
    else
        HandleRangedPositioning();

    return false;
}

bool IccLichKingWinterAction::FixPlatformPosition()
{
    if (std::abs(bot->GetPositionZ() - PLATFORM_Z) > 1.0f)
    {
        bot->TeleportTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                        PLATFORM_Z, bot->GetOrientation());
        return true;
    }

    return false;
}

bool IccLichKingWinterAction::ClearInvalidTarget()
{
    Unit* currentTarget = AI_VALUE(Unit*, "current target");
    if (!currentTarget)
        return false;

    Unit* boss = AI_VALUE2(Unit*, "find target", "the lich king");
    bool doClear = false;

    // Bots must not fight the boss during Remorseless Winter
    if (boss && currentTarget == boss)
        doClear = true;

    // Tanks must not chase ice spheres
    if (PlayerbotAI::IsTank(bot) && IsIceSphere(currentTarget->GetEntry()))
        doClear = true;

    if (doClear)
    {
        context->GetValue<Unit*>("current target")->Set(nullptr);
        bot->AttackStop();
        bot->SetTarget(ObjectGuid::Empty);
        return true;
    }

    return false;
}

Position const* IccLichKingWinterAction::GetMainTankPosition()
{
    // Use group centroid so the chosen frost slot follows the majority of the
    // raid, not the tanks. Non-tanks can't survive Remorseless Winter ticks
    // while traversing the platform, so dragging them to a far slot just
    // because tanks parked there gets them killed. Tanks tolerate a few
    // ticks and will reroute to the majority slot too.
    Position ref = ComputeGroupCentroid(bot);

    // #316: Defile puddles from phase 2 never despawn (the summon has no duration and the transition keeps
    // them), and a bot chasing a Val'kyr to the edge drops them on the outer ring, next to the frost spots.
    // Skip a spot whose melee or ranged point is under a puddle; the defile evacuation below also targets
    // these spots. No puddle (always so in the 1->2 transition) keeps the plain choice.
    static constexpr float SPOT_DEFILE_MARGIN = 2.0f;
    Position const* const melee[3] = {&ICC_LK_FROST1_POSITION, &ICC_LK_FROST2_POSITION, &ICC_LK_FROST3_POSITION};
    Position const* const ranged[3] = {&ICC_LK_FROSTR1_POSITION, &ICC_LK_FROSTR2_POSITION, &ICC_LK_FROSTR3_POSITION};
    Position const* best = nullptr;
    float bestDist = std::numeric_limits<float>::max();
    bool anyUnsafe = false;
    for (int i = 0; i < 3; ++i)
    {
        if (!IsPositionSafeFromDefile(melee[i]->GetPositionX(), melee[i]->GetPositionY(), PLATFORM_Z,
                                      SPOT_DEFILE_MARGIN) ||
            !IsPositionSafeFromDefile(ranged[i]->GetPositionX(), ranged[i]->GetPositionY(), PLATFORM_Z,
                                      SPOT_DEFILE_MARGIN))
        {
            anyUnsafe = true;
            continue;
        }

        float const d = std::hypot(ref.GetPositionX() - melee[i]->GetPositionX(),
                                   ref.GetPositionY() - melee[i]->GetPositionY());
        if (d < bestDist)
        {
            bestDist = d;
            best = melee[i];
        }
    }

    if (anyUnsafe && best)
        return best;

    return &SelectClosestOf3(ref, ICC_LK_FROST1_POSITION, ICC_LK_FROST2_POSITION, ICC_LK_FROST3_POSITION);
}

Position const* IccLichKingWinterAction::GetMainTankRangedPosition()
{
    Position const* melee = GetMainTankPosition();

    if (melee == &ICC_LK_FROST1_POSITION)
        return &ICC_LK_FROSTR1_POSITION;
    if (melee == &ICC_LK_FROST2_POSITION)
        return &ICC_LK_FROSTR2_POSITION;

    return &ICC_LK_FROSTR3_POSITION;
}

bool IccLichKingWinterAction::IsPositionSafeFromDefile(float x, float y, float /*z*/, float minSafeDistance) const
{
    static constexpr float SAFETY_MARGIN = 3.0f;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || unit->GetEntry() != DEFILE_NPC_ID)
            continue;

        float const currentRadius = GetDefileEffectiveRadius(unit, bot->GetRaidDifficulty());

        float const dx = x - unit->GetPositionX();
        float const dy = y - unit->GetPositionY();

        if (std::sqrt(dx * dx + dy * dy) < currentRadius + SAFETY_MARGIN + minSafeDistance)
            return false;
    }

    return true;
}

bool IccLichKingWinterAction::IsPositionSafeFromShadowTraps(float x, float y) const
{
    // Shadow trap has a fixed 12 yd lethal radius (matches the SAFE_DISTANCE
    // used by IccLichKingShadowTrapAction).
    static constexpr float TRAP_SAFE_RADIUS = 12.0f;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || unit->GetEntry() != NPC_SHADOW_TRAP)
            continue;

        float const dx = x - unit->GetPositionX();
        float const dy = y - unit->GetPositionY();

        if (std::sqrt(dx * dx + dy * dy) < TRAP_SAFE_RADIUS)
            return false;
    }

    return true;
}

bool IccLichKingWinterAction::TryMoveToPosition(float targetX, float targetY, float targetZ, bool forced)
{
    float const dx = targetX - bot->GetPositionX();
    float const dy = targetY - bot->GetPositionY();
    float const dist = std::hypot(dx, dy);

    if (dist < 0.1f)
        return true;

    MovementPriority const priority = forced
        ? MovementPriority::MOVEMENT_FORCED
        : MovementPriority::MOVEMENT_COMBAT;

    if (IsPositionSafeFromDefile(targetX, targetY, targetZ, 3.0f) &&
        IsPositionSafeFromShadowTraps(targetX, targetY) &&
        bot->IsWithinLOS(targetX, targetY, targetZ))
    {
        // Sample the straight-line path for defile and shadow trap crossings
        bool pathSafe = true;
        static constexpr float PATH_CHECK_INTERVAL = 3.0f;
        int const numChecks = std::max(1, static_cast<int>(dist / PATH_CHECK_INTERVAL));

        for (int i = 1; i < numChecks; ++i)
        {
            float const t = static_cast<float>(i) / static_cast<float>(numChecks);
            float const checkX = bot->GetPositionX() + dx * t;
            float const checkY = bot->GetPositionY() + dy * t;

            if (!IsPositionSafeFromDefile(checkX, checkY, targetZ, 2.0f) ||
                !IsPositionSafeFromShadowTraps(checkX, checkY))
            {
                pathSafe = false;
                break;
            }
        }

        if (pathSafe)
        {
            MoveTo(bot->GetMapId(), targetX, targetY, targetZ, false, false, false, true, priority, true, false);
            return true;
        }
        // Path crosses defile or shadow trap — fall through to arc-stepping logic
    }

    // Arc-stepping: rotate around the movement direction to find a way around defile/traps
    static constexpr int STEPS = 8;
    static constexpr float STEP_DIST = 8.0f;

    float const dirX = dx / dist;
    float const dirY = dy / dist;

    for (int i = 1; i <= STEPS; ++i)
    {
        for (int sign : {1, -1})
        {
            float const arc = float(M_PI) / STEPS * i * sign;
            float const cosA = std::cos(arc);
            float const sinA = std::sin(arc);

            float const testX = bot->GetPositionX() + (dirX * cosA - dirY * sinA) * STEP_DIST;
            float const testY = bot->GetPositionY() + (dirX * sinA + dirY * cosA) * STEP_DIST;

            if (!IsPositionSafeFromDefile(testX, testY, targetZ, 3.0f))
                continue;
            if (!IsPositionSafeFromShadowTraps(testX, testY))
                continue;
            if (!bot->IsWithinLOS(testX, testY, targetZ))
                continue;

            MoveTo(bot->GetMapId(), testX, testY, targetZ, false, false, false, true, priority, true, false);
            return false;
        }
    }

    // Probe along the direct path, shortening the distance until safe
    static constexpr float PROBE_STEP = 5.0f;

    for (float probeLen = dist - PROBE_STEP; probeLen >= PROBE_STEP; probeLen -= PROBE_STEP)
    {
        float probeX = bot->GetPositionX() + dirX * probeLen;
        float probeY = bot->GetPositionY() + dirY * probeLen;
        float probeZ = targetZ;
        bot->UpdateAllowedPositionZ(probeX, probeY, probeZ);

        if (!IsPositionSafeFromDefile(probeX, probeY, probeZ, 3.0f))
            continue;
        if (!IsPositionSafeFromShadowTraps(probeX, probeY))
            continue;
        if (!bot->IsWithinLOS(probeX, probeY, probeZ))
            continue;

        MoveTo(bot->GetMapId(), probeX, probeY, probeZ,
               false, false, false, true, priority, true, false);
        return false;
    }

    // Small nudge forward
    {
        float nudgeX = bot->GetPositionX() + dirX * 2.0f;
        float nudgeY = bot->GetPositionY() + dirY * 2.0f;
        float nudgeZ = targetZ;
        bot->UpdateAllowedPositionZ(nudgeX, nudgeY, nudgeZ);

        if (bot->IsWithinLOS(nudgeX, nudgeY, nudgeZ))
        {
            MoveTo(bot->GetMapId(), nudgeX, nudgeY, nudgeZ, false, false, false, true, MovementPriority::MOVEMENT_FORCED, true, false);
            return false;
        }
    }

    // Last resort: move away from the nearest defile to get to safety first
    {
        GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
        Unit* nearestDefile = nullptr;
        float nearestDefileDist = FLT_MAX;

        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || unit->GetEntry() != DEFILE_NPC_ID)
                continue;

            float const d = bot->GetDistance2d(unit);
            if (d < nearestDefileDist)
            {
                nearestDefileDist = d;
                nearestDefile = unit;
            }
        }

        if (nearestDefile)
        {
            float const awayX = bot->GetPositionX() - nearestDefile->GetPositionX();
            float const awayY = bot->GetPositionY() - nearestDefile->GetPositionY();
            float const awayLen = std::hypot(awayX, awayY);

            if (awayLen > 0.1f)
            {
                float const escapeX = bot->GetPositionX() + (awayX / awayLen) * 5.0f;
                float const escapeY = bot->GetPositionY() + (awayY / awayLen) * 5.0f;

                MoveTo(bot->GetMapId(), escapeX, escapeY, targetZ,
                       false, false, false, true,
                       MovementPriority::MOVEMENT_FORCED, true, false);
                return false;
            }
        }
    }

    // No defile nearby — safe to move directly to the target.

    if (bot->IsWithinLOS(targetX, targetY, targetZ))
    {
        botAI->Reset();
        MoveTo(bot->GetMapId(), targetX, targetY, targetZ, false, false, false, true, MovementPriority::MOVEMENT_FORCED, true, false);
    }

    return false;
}

bool IccLichKingWinterAction::IsValidCollectibleAdd(Unit* unit) const
{
    return IsLkCollectibleAdd(unit);
}

bool IccLichKingWinterAction::HandleTankPositioning()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "the lich king");
    if (!boss)
        return false;

    // Both tanks converge on the same frost position
    Position const& frostPos = *GetMainTankPosition();
    static constexpr float FROST_AT_POS_TOLERANCE = 3.0f;

    if (PlayerbotAI::IsMainTank(bot))
    {
        float const dist = bot->GetDistance2d(frostPos.GetPositionX(), frostPos.GetPositionY());
        auto& s_mtInbound = IcecrownHelpers::IccState(bot->GetInstanceId()).mtAddInbound;
        ObjectGuid const mtKey = bot->GetGUID();

        // Hysteresis: converge to 3y once, then add management owns movement
        // within a 12y leash. A single threshold flip-flops: orienting steps
        // push past 3y and the walk-back (with its reset) yanks him straight
        // back every other tick.
        static constexpr float FROST_LEASH = 12.0f;

        if (dist > (s_mtInbound[mtKey] ? FROST_AT_POS_TOLERANCE : FROST_LEASH))
        {
            if (!s_mtInbound[mtKey])
            {
                bot->AttackStop();
                bot->CastStop();
                bot->SetTarget(ObjectGuid::Empty);
                context->GetValue<Unit*>("current target")->Set(nullptr);
                botAI->Reset();
                s_mtInbound[mtKey] = true;
            }
            TryMoveToPosition(frostPos.GetPositionX(), frostPos.GetPositionY(), PLATFORM_Z, true);
            return false;
        }

        s_mtInbound[mtKey] = false;
        return HandleMainTankAddManagement(boss, &frostPos);
    }

    if (PlayerbotAI::IsAssistTank(bot))
        return HandleAssistTankAddManagement(boss, &frostPos);

    return false;
}

bool IccLichKingWinterAction::HandleMeleePositioning()
{
    // Frost engagement zone: bots within MELEE_FLANK_RADIUS of the frost anchor
    // are considered "engaged" and trusted to flank. Outside, they're inbound
    // and may need to wait at the ranged anchor for MT to gain control.
    static constexpr float MELEE_FLANK_RADIUS = 10.0f;
    Position const& tankPos = *GetMainTankPosition();
    float const distToPos = bot->GetDistance2d(tankPos.GetPositionX(), tankPos.GetPositionY());

    // Transition guard: only retreat to ranged frost position if the bot is
    // still inbound (outside the engagement zone) AND a nearby Shambling is
    // not yet under MT control. Once engaged, trust flank logic — no retreats.
    if (distToPos > MELEE_FLANK_RADIUS)
    {
        Unit* mainTank = AI_VALUE(Unit*, "main tank");
        if (mainTank && mainTank->IsAlive())
        {
            static constexpr float NEARBY_SHAMBLING_RANGE = 10.0f;
            GuidVector const& transNpcs = AI_VALUE(GuidVector, "nearest hostile npcs");
            bool nearbyShamblingLoose = false;

            for (ObjectGuid const& guid : transNpcs)
            {
                Unit* add = botAI->GetUnit(guid);
                if (!add || !add->IsAlive())
                    continue;

                if (!IsLkShambling(add->GetEntry()))
                    continue;

                if (bot->GetExactDist2d(add) > NEARBY_SHAMBLING_RANGE)
                    continue;

                Unit* victim = add->GetVictim();
                if (!victim || victim->GetGUID() != mainTank->GetGUID())
                {
                    nearbyShamblingLoose = true;
                    break;
                }
            }

            if (nearbyShamblingLoose)
            {
                Position const& rangedPos = *GetMainTankRangedPosition();
                TryMoveToPosition(rangedPos.GetPositionX(), rangedPos.GetPositionY(), PLATFORM_Z, true);
                return false;
            }
        }
    }

    // No re-anchor to tank position: flanking owns positioning. Pulling melee
    // toward MT during winter puts bots in front of shamblings (frontal cone).

    // Only adds within MT_ADD_RANGE of the main tank are valid melee targets.
    // Adds further out are not under tank control — engaging them puts bots
    // in front of unrooted shamblings.
    static constexpr float MT_ADD_RANGE = 5.0f;
    Unit* mainTank = AI_VALUE(Unit*, "main tank");

    auto addNearMT = [&](Unit* add) -> bool
    {
        return mainTank && mainTank->IsAlive() && add &&
               add->GetDistance2d(mainTank) <= MT_ADD_RANGE;
    };

    // Acquire a valid add target
    Unit* currentTarget = AI_VALUE(Unit*, "current target");
    if (!currentTarget || !currentTarget->IsAlive() ||
        !IsLkCollectibleAdd(currentTarget) || IsIceSphere(currentTarget->GetEntry()) ||
        !addNearMT(currentTarget))
    {
        Unit* newTarget = nullptr;

        // Priority: skull-marked target (only if near MT)
        if (Group* group = bot->GetGroup())
        {
            Unit* skull = botAI->GetUnit(group->GetTargetIcon(RtiTargetValue::skullIndex));
            if (skull && skull->IsAlive() && IsLkCollectibleAdd(skull) && addNearMT(skull))
                newTarget = skull;
        }

        // Fallback: nearest valid add within MT range
        if (!newTarget)
        {
            GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
            float closestDist = FLT_MAX;

            for (ObjectGuid const& guid : npcs)
            {
                Unit* add = botAI->GetUnit(guid);
                if (!IsLkCollectibleAdd(add))
                    continue;
                if (!addNearMT(add))
                    continue;

                float const d = bot->GetDistance(add);
                if (d < closestDist)
                {
                    closestDist = d;
                    newTarget = add;
                }
            }
        }

        if (!newTarget)
            return false;

        context->GetValue<Unit*>("current target")->Set(newTarget);
        bot->SetTarget(newTarget->GetGUID());
        currentTarget = newTarget;
    }

    // A flank slot must be out of the frontal cone of EVERY nearby shambling
    // and spirit, not just the current target: their frontals hit whoever
    // stands in them regardless of who the bot is attacking.
    GuidVector const& coneNpcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    auto inAddFrontalCone = [&](float x, float y) -> bool
    {
        static constexpr float ADD_CONE_RANGE = 15.0f;
        static constexpr float ADD_FRONTAL_ARC = 2.0f * float(M_PI) / 3.0f;
        Position const slot(x, y);

        for (ObjectGuid const& guid : coneNpcs)
        {
            Unit* add = botAI->GetUnit(guid);
            if (!add || !add->IsAlive())
                continue;

            uint32 const entry = add->GetEntry();
            if (!IsLkShambling(entry) && !IsLkRagingSpirit(entry))
                continue;

            if (add->GetExactDist2d(x, y) > ADD_CONE_RANGE)
                continue;

            if (add->HasInArc(ADD_FRONTAL_ARC, &slot))
                return true;
        }

        return false;
    };

    // Settle band: if a candidate flank slot is safe AND the bot is already
    // within FLANK_SETTLE_DIST of it, stay put and attack — no per-tick step
    // (prevents back-and-forth jitter near the slot).
    static constexpr float FLANK_SETTLE_DIST = 2.0f;

    // Position behind the current melee target using mainTank→add vector
    if (mainTank && mainTank->IsAlive())
    {
        float const vecX = currentTarget->GetPositionX() - mainTank->GetPositionX();
        float const vecY = currentTarget->GetPositionY() - mainTank->GetPositionY();
        float const vecLen = std::hypot(vecX, vecY);

        if (vecLen > 0.1f)
        {
            float const dirX = vecX / vecLen;
            float const dirY = vecY / vecLen;

            static constexpr std::array<float, 5> Arcs = {0.0f, 0.35f, -0.35f, 0.70f, -0.70f};

            for (float const arc : Arcs)
            {
                float const cosA = std::cos(arc);
                float const sinA = std::sin(arc);
                float const rotX = dirX * cosA - dirY * sinA;
                float const rotY = dirX * sinA + dirY * cosA;

                float const destX = currentTarget->GetPositionX() + rotX * BEHIND_DISTANCE;
                float const destY = currentTarget->GetPositionY() + rotY * BEHIND_DISTANCE;

                float const bDx = destX - bot->GetPositionX();
                float const bDy = destY - bot->GetPositionY();
                float const bDist = std::hypot(bDx, bDy);

                if (!IsPositionSafeFromDefile(destX, destY, bot->GetPositionZ(), 2.0f))
                    continue;
                if (!bot->IsWithinLOS(destX, destY, bot->GetPositionZ()))
                    continue;
                if (inAddFrontalCone(destX, destY))
                    continue;

                if (bDist < FLANK_SETTLE_DIST)
                {
                    bot->SetFacingToObject(currentTarget);
                    Attack(currentTarget);
                    return false;
                }

                float const step = std::min(1.25f, bDist);
                TryMoveToPosition(bot->GetPositionX() + (bDx / bDist) * step, bot->GetPositionY() + (bDy / bDist) * step, bot->GetPositionZ(), true);
                return false;
            }
        }
    }

    // Fallback: stored orientation-based angles
    static constexpr std::array<float, 6> BehindAngles =
    {
        float(M_PI),           // 180° directly behind
        float(M_PI) * 0.75f,   // 135° left-rear flank
        float(M_PI) * 1.25f,   // 225° right-rear flank
        float(M_PI) * 0.5f,    // 90°  left flank
        float(M_PI) * 1.5f,    // 270° right flank
        float(M_PI) * 0.875f,  // 157° closer left-rear
    };

    for (float const angleOffset : BehindAngles)
    {
        float const angle = currentTarget->GetOrientation() + angleOffset;
        float const destX = currentTarget->GetPositionX() + std::cos(angle) * BEHIND_DISTANCE;
        float const destY = currentTarget->GetPositionY() + std::sin(angle) * BEHIND_DISTANCE;

        float const bDx = destX - bot->GetPositionX();
        float const bDy = destY - bot->GetPositionY();
        float const bDist = std::hypot(bDx, bDy);

        if (!IsPositionSafeFromDefile(destX, destY, bot->GetPositionZ(), 2.0f))
            continue;
        if (!bot->IsWithinLOS(destX, destY, bot->GetPositionZ()))
            continue;
        if (inAddFrontalCone(destX, destY))
            continue;

        if (bDist < FLANK_SETTLE_DIST)
        {
            bot->SetFacingToObject(currentTarget);
            Attack(currentTarget);
            return false;
        }

        float const step = std::min(1.25f, bDist);
        TryMoveToPosition(bot->GetPositionX() + (bDx / bDist) * step,
                          bot->GetPositionY() + (bDy / bDist) * step,
                          bot->GetPositionZ(), true);
        return false;
    }

    bot->SetFacingToObject(currentTarget);
    Attack(currentTarget);
    return false;
}

bool IccLichKingWinterAction::HandleRangedPositioning()
{
    Position const& targetPos = *GetMainTankRangedPosition();

    // Evacuate defile first
    if (!IsPositionSafeFromDefile(bot->GetPositionX(), bot->GetPositionY(),
                                  bot->GetPositionZ(), 3.0f))
    {
        TryMoveToPosition(targetPos.GetPositionX(), targetPos.GetPositionY(), PLATFORM_Z, true);
        return false;
    }

    // Move to ranged frost position. Clear target + reset only on the FIRST
    // tick of the inbound phase — otherwise we cancel the bot's own movement
    // every tick and it ends up walking 1y per cycle.
    auto& s_rangedInbound = IcecrownHelpers::IccState(bot->GetInstanceId()).rangedInbound;
    ObjectGuid const rangedKey = bot->GetGUID();
    bool const farFromAnchor =
        bot->GetDistance2d(targetPos.GetPositionX(), targetPos.GetPositionY()) > 2.0f;

    if (farFromAnchor)
    {
        bool const wasInbound = s_rangedInbound[rangedKey];
        if (!wasInbound)
        {
            bot->AttackStop();
            bot->CastStop();
            bot->SetTarget(ObjectGuid::Empty);
            context->GetValue<Unit*>("current target")->Set(nullptr);
            botAI->Reset();
            s_rangedInbound[rangedKey] = true;
        }
        TryMoveToPosition(targetPos.GetPositionX(), targetPos.GetPositionY(), PLATFORM_Z, true);
        // Skip target acquisition while inbound — Attack() would cancel movement.
        return false;
    }

    s_rangedInbound[rangedKey] = false;

    if (!PlayerbotAI::IsRangedDps(bot))
        return false;

    static constexpr float SPHERE_RANGE = 30.0f;

    // Keep attacking current sphere if still alive and in range
    Unit* cur = bot->GetVictim();
    if (cur && cur->IsAlive() && IsIceSphere(cur->GetEntry()) &&
        bot->GetDistance(cur) <= SPHERE_RANGE)
    {
        bot->SetFacingToObject(cur);
        Attack(cur);
        return false;
    }

    // Drop stale sphere target
    if (cur && IsIceSphere(cur->GetEntry()))
    {
        bot->AttackStop();
        bot->SetTarget(ObjectGuid::Empty);
    }

    // Find the nearest sphere within range
    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    Unit* nearestSphere = nullptr;
    float nearestDist = SPHERE_RANGE;

    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || !IsIceSphere(unit->GetEntry()))
            continue;

        float const d = bot->GetDistance(unit);
        if (d < nearestDist)
        {
            nearestDist = d;
            nearestSphere = unit;
        }
    }

    if (nearestSphere)
    {
        bot->SetTarget(nearestSphere->GetGUID());
        bot->SetFacingToObject(nearestSphere);
        Attack(nearestSphere);
        return true;
    }

    // No spheres — engage skull-marked add or nearest valid add
    Unit* addTarget = nullptr;
    if (Group* group = bot->GetGroup())
    {
        Unit* skull = botAI->GetUnit(group->GetTargetIcon(RtiTargetValue::skullIndex));
        if (skull && skull->IsAlive() && IsLkCollectibleAdd(skull))
            addTarget = skull;
    }

    if (!addTarget)
    {
        float closestDist = SPHERE_RANGE;
        for (ObjectGuid const& guid : npcs)
        {
            Unit* add = botAI->GetUnit(guid);
            if (!IsLkCollectibleAdd(add))
                continue;

            float const d = bot->GetDistance(add);
            if (d < closestDist)
            {
                closestDist = d;
                addTarget = add;
            }
        }
    }

    if (addTarget)
    {
        context->GetValue<Unit*>("current target")->Set(addTarget);
        bot->SetTarget(addTarget->GetGUID());
        bot->SetFacingToObject(addTarget);
        Attack(addTarget);
        return true;
    }

    return false;
}

bool IccLichKingWinterAction::HandleMainTankAddManagement(Unit*, Position const* frostPos)
{
    static constexpr float ENGAGE_RADIUS = 12.0f;
    static constexpr float TAUNT_RADIUS = 30.0f;
    static constexpr int AOE_TAUNT_MIN = 2;

    bool hasAliveAssistTank = false;
    if (Group* group = bot->GetGroup())
    {
        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
        {
            Player* member = itr->GetSource();
            if (member && member->IsAlive() && member != bot && PlayerbotAI::IsAssistTank(member))
            {
                hasAliveAssistTank = true;
                break;
            }
        }
    }

    GuidVector const& targets = AI_VALUE(GuidVector, "possible targets");

    Unit* targetAdd = nullptr;
    int nearbyCount = 0;

    auto typeRank = [](Unit* u) -> int
    {
        uint32 const e = u->GetEntry();
        if (IsLkShambling(e))
            return 2;
        if (IsLkRagingSpirit(e))
            return 1;
        return 0;
    };

    auto rescueRank = [&](Unit* u) -> int
    {
        Unit* v = u->GetVictim();
        return v && v->IsPlayer() && !PlayerbotAI::IsTank(v->ToPlayer()) ? 1 : 0;
    };

    auto better = [&](Unit* cand, Unit* cur) -> bool
    {
        if (!cur)
            return true;
        int const tc = typeRank(cand);
        int const tr = typeRank(cur);
        if (tc != tr)
            return tc > tr;
        int const rc = rescueRank(cand);
        int const rr = rescueRank(cur);
        if (rc != rr)
            return rc > rr;
        return bot->GetDistance(cand) < bot->GetDistance(cur);
    };

    for (ObjectGuid const& guid : targets)
    {
        Unit* add = botAI->GetUnit(guid);
        if (!IsLkCollectibleAdd(add))
            continue;

        float const addDist = bot->GetDistance(add);
        float const maxEngage = hasAliveAssistTank ? ENGAGE_RADIUS : 25.0f;

        if (addDist <= TAUNT_RADIUS)
            ++nearbyCount;

        Unit* victim = add->GetVictim();

        // Taunt pass: all adds in range that are NOT already on MT
        bool const onMT = victim && victim->IsPlayer() && PlayerbotAI::IsMainTank(victim->ToPlayer());
        if (!onMT && addDist <= TAUNT_RADIUS)
            IccCastClassTaunt(bot, botAI, add);

        // Priority taunt: adds on the assist tank within 10 yd
        bool const onAT = victim && victim->IsPlayer() && PlayerbotAI::IsAssistTank(victim->ToPlayer());
        if (onAT && addDist <= 10.0f)
            IccCastClassTaunt(bot, botAI, add);

        if (nearbyCount >= AOE_TAUNT_MIN)
            CastAoeTaunt(botAI, bot);

        if (addDist > maxEngage)
            continue;

        if (better(add, targetAdd))
            targetAdd = add;
    }

    if (!targetAdd)
    {
        Unit* cur = bot->GetVictim();
        if (cur && !IsLkCollectibleAdd(cur))
            bot->SetTarget(ObjectGuid::Empty);
        return false;
    }

    {
        static constexpr float HOLD_REACH = 3.0f;
        static constexpr float HOLD_TOL   = 1.5f;

        Position const& rangedPos = *GetMainTankRangedPosition();

        // Only step when some add on us is deeper (farther from the ranged
        // anchor) than we are. Chasing centroid + away unconditionally is a
        // treadmill: adds follow every step, dragging the centroid along.
        float const botRadial = bot->GetDistance2d(rangedPos.GetPositionX(), rangedPos.GetPositionY());
        bool behindAll = true;

        float sumX = 0.0f;
        float sumY = 0.0f;
        int count = 0;
        for (ObjectGuid const& guid : targets)
        {
            Unit* add = botAI->GetUnit(guid);
            if (!add || !add->IsAlive())
                continue;

            uint32 const entry = add->GetEntry();
            if (!IsLkShambling(entry) && !IsLkRagingSpirit(entry))
                continue;

            if (add->GetVictim() != bot)
                continue;

            sumX += add->GetPositionX();
            sumY += add->GetPositionY();
            ++count;

            if (add->GetDistance2d(rangedPos.GetPositionX(), rangedPos.GetPositionY()) > botRadial + 1.0f)
                behindAll = false;
        }

        float cx = count > 0 ? sumX / count : targetAdd->GetPositionX();
        float cy = count > 0 ? sumY / count : targetAdd->GetPositionY();

        float awayNx = cx - rangedPos.GetPositionX();
        float awayNy = cy - rangedPos.GetPositionY();
        float const awayLen = std::hypot(awayNx, awayNy);

        if (awayLen > 0.5f)
        {
            awayNx /= awayLen;
            awayNy /= awayLen;
        }
        else
        {
            float const fdx = frostPos->GetPositionX() - rangedPos.GetPositionX();
            float const fdy = frostPos->GetPositionY() - rangedPos.GetPositionY();
            float const flen = std::hypot(fdx, fdy);
            awayNx = flen > 0.01f ? fdx / flen : 1.0f;
            awayNy = flen > 0.01f ? fdy / flen : 0.0f;
        }

        float const holdX = cx + awayNx * HOLD_REACH;
        float const holdY = cy + awayNy * HOLD_REACH;

        if (!behindAll && bot->GetDistance2d(holdX, holdY) > HOLD_TOL)
            TryMoveToPosition(holdX, holdY, PLATFORM_Z, false);
    }

    bot->SetTarget(targetAdd->GetGUID());
    bot->SetFacingToObject(targetAdd);
    Attack(targetAdd);
    return false;
}

bool IccLichKingWinterAction::HandleAssistTankAddManagement(Unit*, Position const* frostPos)
{
    static constexpr float FROST_TOL = 3.0f;
    static constexpr float MELE_RANGE = 5.0f;
    static constexpr float TAUNT_RADIUS = 30.0f;

    GuidVector const& targets = AI_VALUE(GuidVector, "possible targets");

    Unit* mainTank = AI_VALUE(Unit*, "main tank");

    std::vector<Unit*> addsOnUs;
    std::vector<Unit*> addsLoose;

    for (ObjectGuid const& guid : targets)
    {
        Unit* add = botAI->GetUnit(guid);
        if (!IsLkCollectibleAdd(add))
            continue;

        Unit* victim = add->GetVictim();

        // Skip adds already securely held by the main tank
        if (mainTank && victim && victim->GetGUID() == mainTank->GetGUID())
            continue;

        if (victim == bot)
            addsOnUs.push_back(add);
        else
            addsLoose.push_back(add);
    }

    // adds are on us — walk back to frost position
    if (!addsOnUs.empty())
    {
        float const distToFrost = bot->GetExactDist2d(frostPos->GetPositionX(),
                                                       frostPos->GetPositionY());
        if (distToFrost > FROST_TOL)
            TryMoveToPosition(frostPos->GetPositionX(), frostPos->GetPositionY(), PLATFORM_Z, true);

        // Maintain combat target on the way back
        Unit* currentTarget = bot->GetVictim();
        bool keepCurrent = false;

        if (currentTarget && currentTarget->IsAlive())
        {
            for (Unit* add : addsOnUs)
            {
                if (add->GetGUID() == currentTarget->GetGUID())
                {
                    keepCurrent = true;
                    break;
                }
            }
        }

        if (!keepCurrent)
        {
            currentTarget = nullptr;

            // Prefer shambling as combat target
            for (Unit* add : addsOnUs)
            {
                if (IsLkShambling(add->GetEntry()))
                {
                    currentTarget = add;
                    break;
                }
            }

            if (!currentTarget)
                currentTarget = addsOnUs.front();
        }

        if (currentTarget)
        {
            bot->SetTarget(currentTarget->GetGUID());
            bot->SetFacingToObject(currentTarget);
            Attack(currentTarget);
        }

        return false;
    }

    // return to frost position if we drifted
    float const distToFrost = bot->GetExactDist2d(frostPos->GetPositionX(),
                                                   frostPos->GetPositionY());
    if (distToFrost > FROST_TOL)
    {
        botAI->Reset();
        TryMoveToPosition(frostPos->GetPositionX(), frostPos->GetPositionY(), PLATFORM_Z, true);

        Unit* cur = bot->GetVictim();
        if (cur && !IsLkCollectibleAdd(cur))
            bot->SetTarget(ObjectGuid::Empty);
        return false;
    }

    // at frost position, collect the nearest loose add
    Unit* targetAdd = nullptr;
    float closestDist = FLT_MAX;

    // Priority 1: rescue add attacking a non-tank
    for (Unit* add : addsLoose)
    {
        Unit* victim = add->GetVictim();
        if (victim && victim->IsPlayer() && !PlayerbotAI::IsTank(victim->ToPlayer()))
        {
            float const dist = bot->GetDistance(add);
            if (dist < closestDist)
            {
                closestDist = dist;
                targetAdd = add;
            }
        }
    }

    // Priority 2: any loose add
    if (!targetAdd)
    {
        for (Unit* add : addsLoose)
        {
            float const dist = bot->GetDistance(add);
            if (dist < closestDist)
            {
                closestDist = dist;
                targetAdd = add;
            }
        }
    }

    if (!targetAdd)
    {
        Unit* cur = bot->GetVictim();
        if (cur && !IsLkCollectibleAdd(cur))
            bot->SetTarget(ObjectGuid::Empty);

        // No loose adds — idle at frost pos but allow lower-priority actions to run
        return false;
    }

    IccCastClassTaunt(bot, botAI, targetAdd);

    // Also taunt other loose adds in range
    for (Unit* add : addsLoose)
    {
        if (add == targetAdd)
            continue;
        if (bot->GetExactDist2d(add) <= TAUNT_RADIUS)
            IccCastClassTaunt(bot, botAI, add);
    }

    // AoE taunt if 2+ loose adds are close enough
    {
        int nearbyLoose = 0;
        for (Unit* add : addsLoose)
        {
            if (bot->GetExactDist2d(add) <= TAUNT_RADIUS)
                ++nearbyLoose;
        }
        if (nearbyLoose >= 2)
            CastAoeTaunt(botAI, bot);
    }

    bot->SetTarget(targetAdd->GetGUID());

    if (closestDist > MELE_RANGE)
    {
        botAI->Reset();
        TryMoveToPosition(targetAdd->GetPositionX(), targetAdd->GetPositionY(), PLATFORM_Z, false);
    }
    else
    {
        bot->SetFacingToObject(targetAdd);
        Attack(targetAdd);
    }

    return false;
}

bool IccLichKingWinterAction::HandlePetManagement()
{
    Pet* pet = bot->GetPet();
    if (!pet || !pet->IsAlive())
        return false;

    CharmInfo* ci = pet->GetCharmInfo();
    if (!ci)
        return false;

    if (PlayerbotAI::IsHeal(bot))
    {
        if (ci->GetCommandState() != COMMAND_FOLLOW)
        {
            pet->AttackStop();
            pet->CastStop();
            pet->GetMotionMaster()->MoveFollow(bot, PET_FOLLOW_DIST, pet->GetFollowAngle());
            ci->SetCommandState(COMMAND_FOLLOW);
            ci->SetIsCommandAttack(false);
            ci->SetIsAtStay(false);
            ci->SetIsReturning(true);
            ci->SetIsCommandFollow(true);
            ci->SetIsFollowing(false);
            ci->RemoveStayPosition();
        }
        return false;
    }

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    Unit* bestTarget = nullptr;
    int bestPriority = -1;
    float bestHpPct = 101.0f;

    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;

        uint32 const entry = unit->GetEntry();
        int priority = -1;

        if (IsLkShambling(entry))
            priority = 3;
        else if (IsLkRagingSpirit(entry))
            priority = 2;
        else if (IsIceSphere(entry))
            priority = 1;

        if (priority < 0)
            continue;

        float const hp = unit->GetHealthPct();
        if (priority > bestPriority || (priority == bestPriority && hp < bestHpPct))
        {
            bestPriority = priority;
            bestHpPct = hp;
            bestTarget = unit;
        }
    }

    if (!bestTarget)
        return false;

    // Skip if the pet is already attacking the right unit
    if (pet->GetVictim() == bestTarget)
        return false;

    ci->SetIsCommandAttack(true);
    ci->SetIsAtStay(false);
    ci->SetIsReturning(false);
    ci->SetIsCommandFollow(false);
    ci->SetIsFollowing(false);
    ci->SetCommandState(COMMAND_ATTACK);

    if (pet->IsAIEnabled)
    {
        pet->AI()->AttackStart(bestTarget);
        pet->GetMotionMaster()->MoveChase(bestTarget);
    }

    return true;
}

bool IccLichKingAddsAction::Execute(Event /*event*/)
{
    // Being carried by a Val'kyr — no actions possible
    if (bot->HasAura(SPELL_HARVEST_SOUL_VALKYR))
        return false;

    Unit* boss = AI_VALUE2(Unit*, "find target", "the lich king");
    LogLkTransition381(bot, boss);
    Difficulty const diff = bot->GetRaidDifficulty();
    bool const hasPlague = botAI->HasAura("Necrotic Plague", bot);
    Unit* const terenas = bot->FindNearestCreature(NPC_TERENAS_MENETHIL_HC, 55.0f);

    // Heroic cheat buffs — apply to all group members
    Creature* lichKing = bot->FindNearestCreature(NPC_THE_LICH_KING, 100.0f);
    if (lichKing && lichKing->IsInCombat() && sPlayerbotAIConfig.EnableICCBuffs && IsHeroicLk(diff))
    {
        Group* buffGroup = bot->GetGroup();
        if (buffGroup)
        {
            for (GroupReference* itr = buffGroup->GetFirstMember(); itr; itr = itr->next())
            {
                Player* member = itr->GetSource();
                if (!member || !member->IsAlive() || !member->IsInWorld())
                    continue;

                IccApplyHeroicBuffToMember(member, true, true);

                if (boss && boss->HealthBelowPct(60) && boss->HealthAbovePct(40) &&
                    !member->HasAura(SPELL_EMPOWERED_BLOOD))
                    member->AddAura(SPELL_EMPOWERED_BLOOD, member);
            }
        }
    }

    // Skull marking: phase 1 marks the boss; phase 2+ prioritises Raging Spirits.
    // Val'kyr marking owns skull while any Val'kyr is actively grabbing — skip here.
    auto const isGrabbingValkyr = [diff](Unit* unit)
    {
        return unit && unit->IsAlive() && IsLkValkyr(unit) && unit->HasAura(SPELL_HARVEST_SOUL_VALKYR) &&
               (!IsHeroicLk(diff) || unit->HealthAbovePct(49));
    };
    bool anyValkyrGrabbing = false;
    if (Group* group = bot->GetGroup())
    {
        {
            GuidVector const& nearbyNpcs = AI_VALUE(GuidVector, "nearest hostile npcs");
            for (ObjectGuid const& guid : nearbyNpcs)
            {
                if (isGrabbingValkyr(botAI->GetUnit(guid)))
                {
                    anyValkyrGrabbing = true;
                    break;
                }
            }
        }

        // "nearest hostile npcs" only holds units this bot can see: a bot without line of sight to the
        // grabbing Val'kyr must not move the skull back to the boss or a spirit while it is on the Val'kyr.
        if (!anyValkyrGrabbing && isGrabbingValkyr(botAI->GetUnit(group->GetTargetIcon(RtiTargetValue::skullIndex))))
            anyValkyrGrabbing = true;

        if (!anyValkyrGrabbing)
        {
            // Phase 3 (boss < 40%, non-winter): skull priority is Raging Spirit > Vile Spirit > boss.
            // During Vile Spirit windows, melee can't reach the spirits — mark boss on cross
            // and route melee DPS there.
            bool phase3 = false;
            if (boss && boss->HealthBelowPct(40) && !IccBossHasRemorselessWinter(boss))
            {
                phase3 = true;

                Unit* currentSkull = botAI->GetUnit(group->GetTargetIcon(RtiTargetValue::skullIndex));
                bool const ragingMarked = currentSkull && currentSkull->IsAlive() &&
                                          IsLkRagingSpirit(currentSkull->GetEntry());

                GuidVector const& p3Npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

                Unit* nearestRaging = nullptr;
                float nearestRagingDist = std::numeric_limits<float>::max();

                for (ObjectGuid const& guid : p3Npcs)
                {
                    Unit* unit = botAI->GetUnit(guid);
                    if (!unit || !unit->IsAlive())
                        continue;

                    if (!IsLkRagingSpirit(unit->GetEntry()))
                        continue;

                    float const dist = bot->GetDistance(unit);
                    if (dist < nearestRagingDist)
                    {
                        nearestRagingDist = dist;
                        nearestRaging = unit;
                    }
                }

                static constexpr uint8 CROSS_ICON = RtiTargetValue::crossIndex;

                // Priority: Raging Spirit > boss. Vile Spirits are not marked
                // (handled positionally by HandleVileSpiritMechanics + AT chase
                // + hunter frost trap).
                if (nearestRaging)
                {
                    if (!ragingMarked && group->GetTargetIcon(RtiTargetValue::skullIndex) != nearestRaging->GetGUID())
                        group->SetTargetIcon(RtiTargetValue::skullIndex, bot->GetGUID(), nearestRaging->GetGUID());
                }
                else if (group->GetTargetIcon(RtiTargetValue::skullIndex) != boss->GetGUID())
                {
                    group->SetTargetIcon(RtiTargetValue::skullIndex, bot->GetGUID(), boss->GetGUID());
                }

                // Cross marker is no longer used for vile windows — clear if set
                if (!group->GetTargetIcon(CROSS_ICON).IsEmpty())
                    group->SetTargetIcon(CROSS_ICON, bot->GetGUID(), ObjectGuid::Empty);

                // Per-bot RTI: melee non-tanks always target skull (boss or raging)
                if (PlayerbotAI::IsMelee(bot) && !PlayerbotAI::IsTank(bot))
                    context->GetValue<std::string>("rti")->Set("skull");
            }

            if (phase3)
            {
                // skip default skull logic
            }
            else if (boss && boss->HealthAbovePct(71))
            {
                if (group->GetTargetIcon(RtiTargetValue::skullIndex) != boss->GetGUID())
                    group->SetTargetIcon(RtiTargetValue::skullIndex, bot->GetGUID(), boss->GetGUID());
            }
            else if (boss)
            {
                Unit* currentSkull = botAI->GetUnit(group->GetTargetIcon(RtiTargetValue::skullIndex));
                bool const spiritMarked = currentSkull && currentSkull->IsAlive() &&
                                          IsLkRagingSpirit(currentSkull->GetEntry());

                if (!spiritMarked)
                {
                    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
                    Unit* nearestSpirit = nullptr;
                    float nearestDist = std::numeric_limits<float>::max();

                    for (ObjectGuid const& guid : npcs)
                    {
                        Unit* unit = botAI->GetUnit(guid);
                        if (!unit || !unit->IsAlive())
                            continue;

                        if (!IsLkRagingSpirit(unit->GetEntry()))
                            continue;

                        float const dist = bot->GetDistance(unit);
                        if (dist < nearestDist)
                        {
                            nearestDist = dist;
                            nearestSpirit = unit;
                        }
                    }

                    if (nearestSpirit)
                    {
                        if (group->GetTargetIcon(RtiTargetValue::skullIndex) != nearestSpirit->GetGUID())
                            group->SetTargetIcon(RtiTargetValue::skullIndex, bot->GetGUID(), nearestSpirit->GetGUID());
                    }
                    else if (group->GetTargetIcon(RtiTargetValue::skullIndex) != boss->GetGUID())
                    {
                        group->SetTargetIcon(RtiTargetValue::skullIndex, bot->GetGUID(), boss->GetGUID());
                    }
                }
            }
        }
    }

    // Val'kyr edge-dive (ongoing)
    if (bot->HasAura(SPELL_VALKYR_CARRY))
    {
        if (bot->GetPositionZ() > 779.0f)
            return JumpTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), 740.01f);

        bot->Kill(bot, bot);
        return true;
    }

    // Detect bots fallen off edge and initiate dive
    if (boss && boss->GetHealthPct() < 70.0f && boss->GetHealthPct() > 40.0f &&
        !IccBossHasRemorselessWinter(boss))
    {
        static constexpr float PLATFORM_CENTER_X = 503.0f;
        static constexpr float PLATFORM_CENTER_Y = -2124.0f;
        static constexpr float PLATFORM_EDGE_MIN = 52.0f;
        static constexpr float PLATFORM_EDGE_MAX = 70.0f;
        static constexpr float PLATFORM_MIN_Z    = 844.0f;

        float const dx = bot->GetPositionX() - PLATFORM_CENTER_X;
        float const dy = bot->GetPositionY() - PLATFORM_CENTER_Y;
        float const platDist = std::hypot(dx, dy);

        if (platDist > PLATFORM_EDGE_MIN && platDist < PLATFORM_EDGE_MAX &&
            bot->GetPositionZ() > PLATFORM_MIN_Z)
        {
            bot->AddAura(SPELL_VALKYR_CARRY, bot);
            return JumpTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), 740.01f);
        }
    }

    if (HandleTeleportationFixes(diff, terenas))
        return true;

    HandleHeroicNonTankPositioning(diff, terenas);
    HandleSpiritMarkingAndTargeting(diff, terenas);

    if (terenas)
        return false;

    // Normal encounter flow
    HandleSoulReaper(botAI, bot);

    if (HandleQuakeMechanics(boss))
        return true;

    HandleShamblingHorrors(boss, hasPlague);

    if (HandleAssistTankAddManagement(boss, diff))
        return true;

    // A grabbing Val'kyr comes before spirit flanking and center stacking: those return early, and
    // center stacking only lets go once the Val'kyr is marked, which used to happen after it (a loop).
    // Defile avoidance still comes first (HandleValkyrMechanics also leaves the Defile target alone).
    if (anyValkyrGrabbing)
    {
        if (HandleDefileMechanics(boss, diff))
            return true;
        if (HandleValkyrMechanics(diff))
            return true;
    }

    if (HandleRagingSpiritFlanking(boss, hasPlague, diff))
        return true;

    HandleMeleePositioning(boss, hasPlague, diff);
    HandleMainTankTargeting(boss, diff);
    HandleNonTankHeroicPositioning(boss, diff, hasPlague);
    HandleRangedPositioning(boss, hasPlague, diff);
    if (HandleDefileMechanics(boss, diff))
        return true;
    if (HandleCenterStacking(boss, diff))
        return true;
    // with a grabbing Val'kyr this already ran above; here it only resets bots still on an old Val'kyr
    if (!anyValkyrGrabbing)
        HandleValkyrMechanics(diff);
    HandleVileSpiritMechanics();
    HandleIceSphereMechanics();

    return false;
}

bool IccLichKingAddsAction::HandleTeleportationFixes(Difficulty diff, Unit* terenas)
{
    static constexpr float PLATFORM_Z  = 840.857f;
    static constexpr float SPIRIT_Z    = 1049.865f;
    static constexpr float MAX_Y_DRIFT = 200.0f;
    static constexpr float MAX_Z_DIFF  = 1.0f;
    static constexpr float SPIRIT_Z_TOLERANCE = 5.0f;

    // Normal mode: snap back if teleported far outside the encounter area
    // (Harvest Soul victim exits Frostmourne room). Land on the main tank,
    // falling back to assist tank, then the fixed adds anchor. Iterate group
    // directly so distance/LOS gating in PartyMemberValue::Check doesn't hide
    // a far-away main tank.
    if (!IsHeroicLk(diff) && std::abs(bot->GetPositionY() - (-2095.7915f)) > MAX_Y_DRIFT)
    {
        Player* mainTank = nullptr;
        Player* assistTank = nullptr;
        if (Group* group = bot->GetGroup())
        {
            for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
            {
                Player* member = itr->GetSource();
                if (!member || !member->IsAlive())
                    continue;
                if (!mainTank && PlayerbotAI::IsMainTank(member))
                    mainTank = member;
                else if (!assistTank && PlayerbotAI::IsAssistTank(member))
                    assistTank = member;
            }
        }
        Unit* anchor = mainTank ? static_cast<Unit*>(mainTank) : static_cast<Unit*>(assistTank);

        if (anchor)
            bot->TeleportTo(bot->GetMapId(), anchor->GetPositionX(), anchor->GetPositionY(),
                            anchor->GetPositionZ(), bot->GetOrientation());
        else
            bot->TeleportTo(bot->GetMapId(),
                            ICC_LICH_KING_ADDS_POSITION.GetPositionX(),
                            ICC_LICH_KING_ADDS_POSITION.GetPositionY(),
                            ICC_LICH_KING_ADDS_POSITION.GetPositionZ(),
                            bot->GetOrientation());
        return true;
    }

    // Fix bots going underground (buggy ice-platform collisions)
    if (!botAI->GetAura("Harvest Soul", bot, false, false) &&
        !botAI->GetAura("Harvest Souls", bot, false, false) &&
        std::abs(bot->GetPositionZ() - PLATFORM_Z) > MAX_Z_DIFF)
    {
        bot->TeleportTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                        PLATFORM_Z, bot->GetOrientation());
        return true;
    }

    // Heroic: keep bot near main tank during Harvest Soul (fall back to Terenas).
    // Resolve main tank via group iteration so distance/LOS gating in
    // PartyMemberValue::Check doesn't hide a far-away main tank.
    if (terenas && botAI->GetAura("Harvest Soul", bot, false, false) &&
        std::abs(bot->GetPositionZ() - SPIRIT_Z) > SPIRIT_Z_TOLERANCE)
    {
        Player* mainTank = nullptr;
        if (Group* group = bot->GetGroup())
        {
            for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
            {
                Player* member = itr->GetSource();
                if (member && member->IsAlive() && PlayerbotAI::IsMainTank(member))
                {
                    mainTank = member;
                    break;
                }
            }
        }
        Unit* anchor = mainTank ? static_cast<Unit*>(mainTank) : terenas;
        bot->TeleportTo(bot->GetMapId(), anchor->GetPositionX(), anchor->GetPositionY(),
                        SPIRIT_Z, bot->GetOrientation());
        return true;
    }

    return false;
}

bool IccLichKingSpiritBombAction::IsBombThreatActive(PlayerbotAI* botAI, Player* bot)
{
    if (!botAI || !bot || !PlayerbotAI::IsMainTank(bot))
        return false;

    Difficulty const diff = bot->GetMap() ? bot->GetMap()->GetDifficulty() : RAID_DIFFICULTY_10MAN_NORMAL;
    if (!IsHeroicLk(diff))
        return false;

    if (!bot->FindNearestCreature(NPC_TERENAS_MENETHIL_HC, 55.0f))
        return false;

    GuidVector const& npcs = botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest hostile npcs")->Get();
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && unit->GetEntry() == NPC_SPIRIT_BOMB)
            return true;
    }

    return false;
}

bool IccLichKingSpiritBombAction::Execute(Event)
{
    Difficulty const diff = bot->GetMap() ? bot->GetMap()->GetDifficulty() : RAID_DIFFICULTY_10MAN_NORMAL;
    Unit* terenas = bot->FindNearestCreature(NPC_TERENAS_MENETHIL_HC, 55.0f);

    if (!PlayerbotAI::IsMainTank(bot) || !terenas || !IsHeroicLk(diff))
        return false;

    // Snap back to spirit-room Z if glitched through the floor
    static constexpr float SPIRIT_Z = 1049.865f;
    static constexpr float SPIRIT_Z_TOLERANCE = 5.0f;
    if (std::abs(bot->GetPositionZ() - SPIRIT_Z) > SPIRIT_Z_TOLERANCE)
    {
        bot->TeleportTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                        SPIRIT_Z, bot->GetOrientation());
        return true;
    }

    static constexpr float SAFE_DIST = 14.0f;
    static constexpr float SAFE_HEIGHT = 12.0f;
    static constexpr float DENSITY_RADIUS = 10.0f;
    static constexpr float DENSITY_PENALTY = 10.0f;
    static constexpr float MAX_HEIGHT_DIFF = 8.0f;
    static constexpr uint32 UNSAFE_MEM_MS = 15000;

    IcecrownHelpers::IccInstanceState& st = IcecrownHelpers::IccState(bot->GetInstanceId());
    float& lastUnsafeX = st.defileLastUnsafeX;
    float& lastUnsafeY = st.defileLastUnsafeY;
    uint32& lastUnsafeTime = st.defileLastUnsafeTime;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    std::vector<Unit*> bombs;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && unit->GetEntry() == NPC_SPIRIT_BOMB)
            bombs.push_back(unit);
    }

    if (bombs.empty())
        return false;

    // Check current position safety
    bool currentlySafe = true;
    for (Unit const* bomb : bombs)
    {
        float const hDist = std::hypot(bot->GetPositionX() - bomb->GetPositionX(),
                                       bot->GetPositionY() - bomb->GetPositionY());
        float const vDist = std::abs(bot->GetPositionZ() - bomb->GetPositionZ());

        if (hDist < SAFE_DIST && vDist <= SAFE_HEIGHT)
        {
            currentlySafe = false;
            break;
        }
    }

    if (currentlySafe)
        return true;

    lastUnsafeX = bot->GetPositionX();
    lastUnsafeY = bot->GetPositionY();
    lastUnsafeTime = getMSTime();

    // Search for the best nearby safe position
    static constexpr std::array<float, 5> SearchDistances = {6.0f, 10.0f, 15.0f, 20.0f, 25.0f};
    static constexpr int ANGLE_COUNT = 36;

    float bestScore = -std::numeric_limits<float>::max();
    float bestX = 0.0f;
    float bestY = 0.0f;
    float bestZ = 0.0f;
    bool found = false;

    for (float const radius : SearchDistances)
    {
        for (int i = 0; i < ANGLE_COUNT; ++i)
        {
            float const angle = i * 2.0f * float(M_PI) / ANGLE_COUNT;
            float const testX = bot->GetPositionX() + radius * std::cos(angle);
            float const testY = bot->GetPositionY() + radius * std::sin(angle);
            float testZ = bot->GetPositionZ();

            bot->UpdateAllowedPositionZ(testX, testY, testZ);

            if (std::abs(testZ - bot->GetPositionZ()) >= MAX_HEIGHT_DIFF)
                continue;
            if (!bot->IsWithinLOS(testX, testY, testZ))
                continue;

            bool posSafe = true;
            float minHDist = std::numeric_limits<float>::max();
            int nearbyCount = 0;

            for (Unit const* bomb : bombs)
            {
                float const hDist = std::hypot(testX - bomb->GetPositionX(),
                                               testY - bomb->GetPositionY());
                float const vDist = std::abs(testZ - bomb->GetPositionZ());

                minHDist = std::min(minHDist, hDist);

                if (hDist < DENSITY_RADIUS)
                    ++nearbyCount;

                if (hDist < SAFE_DIST && vDist <= SAFE_HEIGHT)
                {
                    posSafe = false;
                    break;
                }
            }

            if (!posSafe)
                continue;

            if (lastUnsafeTime != 0 && (getMSTime() - lastUnsafeTime) < UNSAFE_MEM_MS &&
                std::hypot(testX - lastUnsafeX, testY - lastUnsafeY) < SAFE_DIST)
                continue;

            float const distBonus = std::max(0.0f, 30.0f - radius);
            float const score = minHDist - nearbyCount * DENSITY_PENALTY + distBonus;

            if (score > bestScore)
            {
                bestScore = score;
                bestX = testX;
                bestY = testY;
                bestZ = testZ;
                found = true;
            }
        }

        if (found && radius <= 15.0f)
            break;
    }

    // Fallback: surrounded with no clean path. Pick direction where the
    // blocking bomb is highest on Z axis and move thru there
    if (!found)
    {
        float bestEscapeZ = std::numeric_limits<float>::max();
        for (float const radius : SearchDistances)
        {
            for (int i = 0; i < ANGLE_COUNT; ++i)
            {
                float const angle = i * 2.0f * float(M_PI) / ANGLE_COUNT;
                float const testX = bot->GetPositionX() + radius * std::cos(angle);
                float const testY = bot->GetPositionY() + radius * std::sin(angle);
                float testZ = bot->GetPositionZ();

                bot->UpdateAllowedPositionZ(testX, testY, testZ);

                if (std::abs(testZ - bot->GetPositionZ()) >= MAX_HEIGHT_DIFF)
                    continue;
                if (!bot->IsWithinLOS(testX, testY, testZ))
                    continue;

                // Highest blocking bomb on the line from bot to test pos
                float worstBombZ = -std::numeric_limits<float>::max();
                bool blocked = false;
                for (Unit const* bomb : bombs)
                {
                    float const hDist = std::hypot(testX - bomb->GetPositionX(),
                                                   testY - bomb->GetPositionY());
                    if (hDist < SAFE_DIST)
                    {
                        blocked = true;
                        worstBombZ = std::max(worstBombZ, bomb->GetPositionZ());
                    }
                }

                if (!blocked)
                    continue;

                if (worstBombZ < bestEscapeZ)
                {
                    bestEscapeZ = worstBombZ;
                    bestX = testX;
                    bestY = testY;
                    bestZ = testZ;
                    found = true;
                }
            }

            if (found)
                break;
        }
    }

    if (found && bot->IsWithinLOS(bestX, bestY, bestZ) &&
        std::abs(bestZ - bot->GetPositionZ()) <= MAX_HEIGHT_DIFF)
    {
        MoveTo(bot->GetMapId(), bestX, bestY, bestZ,
               false, false, false, true, MovementPriority::MOVEMENT_FORCED);
    }

    return true;
}

bool IccLichKingAddsAction::HandleHeroicNonTankPositioning(Difficulty diff, Unit* terenas)
{
    if (!terenas || PlayerbotAI::IsMainTank(bot) || !IsHeroicLk(diff))
        return false;

    Unit* mainTank = AI_VALUE(Unit*, "main tank");
    if (!mainTank)
        return false;

    // Stack on main tank — 3-yard threshold avoids micro-jitter
    if (bot->GetExactDist2d(mainTank) > 3.0f)
    {
        MoveTo(bot->GetMapId(), mainTank->GetPositionX(), mainTank->GetPositionY(),
               mainTank->GetPositionZ(), false, false, false, true,
               MovementPriority::MOVEMENT_FORCED);
    }

    return false;
}

bool IccLichKingAddsAction::HandleSpiritMarkingAndTargeting(Difficulty diff, Unit* terenas)
{
    if (!terenas || PlayerbotAI::IsMainTank(bot) || !IsHeroicLk(diff))
        return false;

    Group* group = bot->GetGroup();
    if (!group)
        return false;

    static constexpr uint8 STAR_ICON = RtiTargetValue::starIndex;
    static constexpr float MAX_Z_DIFF = 20.0f;

    auto const spiritTargetsGroup = [&](Unit* spirit) -> bool
    {
        Unit* victim = spirit->GetVictim();
        if (!victim || !victim->IsPlayer())
            return false;

        Group* g = victim->ToPlayer()->GetGroup();
        return g && g->GetGUID() == group->GetGUID();
    };

    Unit* currentMark = botAI->GetUnit(group->GetTargetIcon(STAR_ICON));
    bool const needNewMark = !currentMark || !currentMark->IsAlive();
    bool const markOnTarget = currentMark && currentMark->IsAlive() && spiritTargetsGroup(currentMark);

    if (needNewMark || !markOnTarget)
    {
        GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

        Unit* prioritySpirit = nullptr;
        Unit* nearestSpirit = nullptr;
        float priorityDist = 100.0f;
        float nearestDist = 100.0f;

        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || !unit->isTargetableForAttack())
                continue;

            if (!IsLkWickedSpirit(unit->GetEntry()))
                continue;

            if (std::abs(unit->GetPositionZ() - bot->GetPositionZ()) > MAX_Z_DIFF)
                continue;

            float const dist = bot->GetDistance(unit);
            if (spiritTargetsGroup(unit) && dist < priorityDist)
            {
                prioritySpirit = unit;
                priorityDist = dist;
            }
            if (dist < nearestDist)
            {
                nearestSpirit = unit;
                nearestDist = dist;
            }
        }

        Unit* toMark = prioritySpirit ? prioritySpirit : nearestSpirit;
        if (toMark && (needNewMark || (prioritySpirit && !markOnTarget)))
            group->SetTargetIcon(STAR_ICON, bot->GetGUID(), toMark->GetGUID());
    }

    // Ranged DPS focus the star target
    if (PlayerbotAI::IsRangedDps(bot))
    {
        context->GetValue<std::string>("rti")->Set("star");

        Unit* starTarget = botAI->GetUnit(group->GetTargetIcon(STAR_ICON));
        if (starTarget && starTarget->IsAlive())
        {
            bot->SetTarget(starTarget->GetGUID());
            bot->SetFacingToObject(starTarget);
            Attack(starTarget);
            bot->Kill(bot, starTarget);
            return true;
        }
    }

    return false;
}

bool IccLichKingAddsAction::HandleQuakeMechanics(Unit* boss)
{
    if (!boss)
        return false;

    // Remorseless Winter (60 s) runs out in the same tick the 1.5 s Quake cast starts, the ring shatters 5 s after the
    // hit and the Lich King stays passive at the centre until EVENT_START_ATTACK 5.25 s after it. The whole window is
    // the return window: a COMBAT move during the cast alone lost to pending FORCED moves, and nothing else brought
    // healers and ranged in from the frost positions before the Vile Spirits (#275).
    static constexpr float QUAKE_TARGET = 40.0f;
    static constexpr float BOSS_AT_CENTER = 15.0f;
    static constexpr float RING_RADIUS = 50.0f;

    bool const winter = IccBossHasRemorselessWinter(boss);
    bool const castingQuake = boss->HasUnitState(UNIT_STATE_CASTING) && boss->FindCurrentSpellBySpellId(SPELL_QUAKE);
    Creature const* lichKing = boss->ToCreature();
    bool const passiveAtCenter = lichKing && lichKing->HasReactState(REACT_PASSIVE) && !winter &&
                                 DistToLkCenter2d(boss->GetPositionX(), boss->GetPositionY()) < BOSS_AT_CENTER;

    float const dist = DistToLkCenter2d(bot->GetPositionX(), bot->GetPositionY());

    // Left on the ring after the window (no Winter, not carried): the Defile runner is the only bot allowed out there.
    auto const& defileInfo = IcecrownHelpers::IccState(bot->GetInstanceId()).defileCast;
    bool const defileRunner = !defileInfo.targetGuid.IsEmpty() && defileInfo.targetGuid == bot->GetGUID() &&
                              getMSTimeDiff(defileInfo.castTime, getMSTime()) <= 3000;
    bool const stranded = !winter && boss->HealthBelowPct(71) && dist > RING_RADIUS && !defileRunner &&
                          !bot->HasAura(SPELL_VALKYR_CARRY) && !bot->HasAura(SPELL_HARVEST_SOUL_VALKYR);

    auto& inbound = IcecrownHelpers::IccState(bot->GetInstanceId()).quakeReturnInbound;
    ObjectGuid const key = bot->GetGUID();

    if ((!castingQuake && !passiveAtCenter && !stranded) || dist <= LK_PLATFORM_SAFE_RADIUS)
    {
        inbound[key] = false;
        return false;
    }

    // Same speed cheat the Winter action uses for the run out
    if (!bot->HasAura(SPELL_NITRO_BOOSTS))
        bot->AddAura(SPELL_NITRO_BOOSTS, bot);

    bool const firstTick = !inbound[key];
    if (firstTick)
    {
        bot->AttackStop();
        bot->CastStop();
        bot->SetTarget(ObjectGuid::Empty);
        context->GetValue<Unit*>("current target")->Set(nullptr);
        botAI->Reset();
        inbound[key] = true;
        LOG_INFO("playerbots", "[LK275] quake return instance={} bot={} dist={:.0f} casting={} passive={} stranded={}",
                 bot->GetInstanceId(), bot->GetName(), dist, castingQuake, passiveAtCenter, stranded);
    }

    float const dx = bot->GetPositionX() - ICC_LICH_KING_CENTER_POSITION.GetPositionX();
    float const dy = bot->GetPositionY() - ICC_LICH_KING_CENTER_POSITION.GetPositionY();
    float targetX = ICC_LICH_KING_CENTER_POSITION.GetPositionX() + (dx / dist) * QUAKE_TARGET;
    float targetY = ICC_LICH_KING_CENTER_POSITION.GetPositionY() + (dy / dist) * QUAKE_TARGET;
    float const moveZ = ICC_LICH_KING_CENTER_POSITION.GetPositionZ();

    // #316: Defile puddles from phase 2 stay on the platform through the transition. The straight run in crossed
    // them (every hit grows the puddle) and this handler pre-empts HandleDefileMechanics, so the raid walked
    // through. With puddles around: step out of one first, pick an inner point clear of them (rotating along the
    // 40 yd circle) and walk there around the puddles.
    static constexpr float DEFILE_MARGIN = 3.0f;
    static constexpr float ESCAPE_STEP = 8.0f;
    Difficulty const diff = bot->GetRaidDifficulty();
    std::vector<Unit*> defiles;
    for (ObjectGuid const& guid : AI_VALUE(GuidVector, "nearest hostile npcs"))
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && unit->GetEntry() == DEFILE_NPC_ID)
            defiles.push_back(unit);
    }

    if (defiles.empty())
    {
        MoveTo(bot->GetMapId(), targetX, targetY, moveZ, false, false, false, true, MovementPriority::MOVEMENT_FORCED,
               true, false);
        return true;
    }

    auto IsClear = [&](float x, float y, float margin) -> bool
    {
        for (Unit const* defile : defiles)
        {
            float const d = std::hypot(x - defile->GetPositionX(), y - defile->GetPositionY());
            if (d < GetDefileEffectiveRadius(defile, diff) + margin)
                return false;
        }
        return true;
    };

    float const baseAngle = std::atan2(dy, dx);
    int rotation = 0;
    if (!IsClear(targetX, targetY, DEFILE_MARGIN))
    {
        for (int step = 1; step <= 9 && !rotation; ++step)
        {
            for (int dir : {-1, 1})
            {
                float const angle = baseAngle + dir * step * float(M_PI) / 18.0f;
                float const x = ICC_LICH_KING_CENTER_POSITION.GetPositionX() + QUAKE_TARGET * std::cos(angle);
                float const y = ICC_LICH_KING_CENTER_POSITION.GetPositionY() + QUAKE_TARGET * std::sin(angle);
                if (IsClear(x, y, DEFILE_MARGIN))
                {
                    targetX = x;
                    targetY = y;
                    rotation = dir * step * 10;
                    break;
                }
            }
        }
    }

    bool const inside = !IsClear(bot->GetPositionX(), bot->GetPositionY(), 1.0f);
    float moveX = targetX;
    float moveY = targetY;
    if (inside)
    {
        // Out of the puddle on the side nearest the target: DefileAwareStep finds no clear path from inside one.
        float bestDist = std::numeric_limits<float>::max();
        for (float const reach : {ESCAPE_STEP, ESCAPE_STEP * 2.0f})
        {
            for (int i = 0; i < 16; ++i)
            {
                float const angle = i * float(M_PI) / 8.0f;
                float const x = bot->GetPositionX() + reach * std::cos(angle);
                float const y = bot->GetPositionY() + reach * std::sin(angle);
                if (!IsClear(x, y, 1.0f) || DistToLkCenter2d(x, y) > dist)
                    continue;
                float const d = std::hypot(targetX - x, targetY - y);
                if (d < bestDist)
                {
                    bestDist = d;
                    moveX = x;
                    moveY = y;
                }
            }
            if (bestDist < std::numeric_limits<float>::max())
                break;
        }
    }
    else
    {
        auto const [stepX, stepY] = DefileAwareStep(targetX, targetY, defiles, diff);
        moveX = stepX;
        moveY = stepY;
    }

    if (firstTick)
        LOG_INFO("playerbots",
                 "[LK316] quake return with defiles instance={} bot={} dist={:.0f} defiles={} inside={} rot={}",
                 bot->GetInstanceId(), bot->GetName(), dist, defiles.size(), inside, rotation);

    MoveTo(bot->GetMapId(), moveX, moveY, moveZ, false, false, false, true, MovementPriority::MOVEMENT_FORCED, true,
           false);
    return true;
}

bool IccLichKingAddsAction::HandleRagingSpiritFlanking(Unit* boss, bool hasPlague, Difficulty diff)
{
    if (!boss || PlayerbotAI::IsTank(bot) || hasPlague)
        return false;
    if (IccBossHasRemorselessWinter(boss))
        return false;
    if (bot->GetVehicle())
        return false;
    if (bot->HasAura(SPELL_HARVEST_SOUL_VALKYR) || bot->HasAura(SPELL_VALKYR_CARRY))
        return false;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    // Designated trap hunter (lowest-GUID alive bot hunter) skips flanking when
    // vile spirits are active so HandleVileSpiritMechanics can place the hunter
    // at center for Frost Trap duty. On heroic, raging + vile coexist during P3
    // and would otherwise keep the hunter stuck in flanking.
    if (bot->getClass() == CLASS_HUNTER)
    {
        bool vileAlive = false;
        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (unit && unit->IsAlive() && IsLkVileSpirit(unit))
            {
                vileAlive = true;
                break;
            }
        }

        if (vileAlive)
        {
            if (Group* hunterGroup = bot->GetGroup())
            {
                ObjectGuid bestGuid;
                for (GroupReference* ref = hunterGroup->GetFirstMember(); ref; ref = ref->next())
                {
                    Player* member = ref->GetSource();
                    if (!member || !member->IsAlive())
                        continue;
                    if (member->getClass() != CLASS_HUNTER)
                        continue;
                    if (!GET_PLAYERBOT_AI(member))
                        continue;

                    if (bestGuid.IsEmpty() || member->GetGUID() < bestGuid)
                        bestGuid = member->GetGUID();
                }
                if (!bestGuid.IsEmpty() && bot->GetGUID() == bestGuid)
                    return false;
            }
        }
    }

    std::vector<Unit*> spirits;
    Unit* nearestSpirit = nullptr;
    float nearestDist = std::numeric_limits<float>::max();

    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;
        if (!IsLkRagingSpirit(unit->GetEntry()))
            continue;

        float const dist = bot->GetExactDist2d(unit);
        if (dist > 40.0f)
            continue;

        spirits.push_back(unit);
        if (dist < nearestDist)
        {
            nearestDist = dist;
            nearestSpirit = unit;
        }
    }

    if (spirits.empty())
        return false;

    bool const isRanged = PlayerbotAI::IsRanged(bot);
    static constexpr float RANGED_SAFE_DIST = 15.0f;

    auto IsSafeFromAllSpirits = [&](float x, float y) -> bool
    {
        for (Unit* spirit : spirits)
        {
            float const dx = x - spirit->GetPositionX();
            float const dy = y - spirit->GetPositionY();
            float const d = std::hypot(dx, dy);

            if (isRanged && d < RANGED_SAFE_DIST)
                return false;

            if (d < 0.1f)
                return false;

            // Cone test: dot of spirit's facing vs vector spirit->point.
            // #260: Soul Shriek (69242) is a cone cast at the spirit's victim every 12-15 s, not a
            // half-plane. With dot > 0 (the whole front half) every spirit turn made the melee bots
            // re-run to a new "behind" point and they hit it only when it stood still. Only the
            // front +-60 degrees (dot > cos 60) counts as unsafe now.
            static constexpr float FRONT_CONE_DOT = 0.5f;
            float const dot = (std::cos(spirit->GetOrientation()) * dx +
                               std::sin(spirit->GetOrientation()) * dy) / d;
            if (dot > FRONT_CONE_DOT)
                return false;
        }
        return true;
    };

    // Already safe from every spirit -- nothing to do
    if (IsSafeFromAllSpirits(bot->GetPositionX(), bot->GetPositionY()))
        return false;

    std::vector<Unit*> defiles;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && unit->GetEntry() == DEFILE_NPC_ID)
            defiles.push_back(unit);
    }

    auto IsDefileSafe = [&](float x, float y) -> bool
    {
        static constexpr float SAFETY_MARGIN = 2.0f;
        for (Unit const* defile : defiles)
        {
            float const radius = GetDefileEffectiveRadius(defile, diff);
            float const d = std::hypot(x - defile->GetPositionX(), y - defile->GetPositionY());
            if (d < radius + SAFETY_MARGIN)
                return false;
        }
        return true;
    };

    static constexpr float MELEE_STEP = 7.0f;
    static constexpr float RANGED_STEP = 5.0f;
    float const stepSize = isRanged ? RANGED_STEP : MELEE_STEP;

    auto TryDest = [&](float destX, float destY) -> bool
    {
        float destZ = nearestSpirit->GetPositionZ();
        bot->UpdateAllowedPositionZ(destX, destY, destZ);

        if (!IsSafeFromAllSpirits(destX, destY))
            return false;
        if (!IsDefileSafe(destX, destY))
            return false;
        if (!bot->IsWithinLOS(destX, destY, destZ))
            return false;
        // Spirits still held on the ring right after the Quake must not pull melee back out there
        if (DistToLkCenter2d(destX, destY) > LK_PLATFORM_SAFE_RADIUS)
            return false;

        float const bDx = destX - bot->GetPositionX();
        float const bDy = destY - bot->GetPositionY();
        float const bDist = std::hypot(bDx, bDy);
        if (bDist < 0.5f)
            return false;

        // Ranged: don't chase spirits across the room. Reject destinations that
        // require more than one short hop.
        if (isRanged && bDist > RANGED_STEP * 1.5f)
            return false;

        float const step = std::min(stepSize, bDist);
        float const stepX = bot->GetPositionX() + (bDx / bDist) * step;
        float const stepY = bot->GetPositionY() + (bDy / bDist) * step;
        float stepZ = bot->GetPositionZ();
        bot->UpdateAllowedPositionZ(stepX, stepY, stepZ);

        MoveTo(bot->GetMapId(), stepX, stepY, stepZ,
               false, false, false, true,
               MovementPriority::MOVEMENT_FORCED, true, false);
        return true;
    };

    static constexpr int ANGLE_STEPS = 24;

    if (isRanged)
    {
        // Step away from current bot position. Prefer the direction directly away
        // from the nearest spirit, then sweep outward in alternating angles.
        float const awayX = bot->GetPositionX() - nearestSpirit->GetPositionX();
        float const awayY = bot->GetPositionY() - nearestSpirit->GetPositionY();
        float const awayLen = std::hypot(awayX, awayY);
        float const baseAngle = (awayLen > 0.01f) ? std::atan2(awayY, awayX) : 0.0f;

        for (int i = 0; i < ANGLE_STEPS; ++i)
        {
            int const sign = (i % 2 == 0) ? 1 : -1;
            int const offset = (i + 1) / 2;
            float const angle = baseAngle + sign * offset * (2.0f * float(M_PI) / ANGLE_STEPS);

            float const destX = bot->GetPositionX() + std::cos(angle) * RANGED_STEP;
            float const destY = bot->GetPositionY() + std::sin(angle) * RANGED_STEP;

            if (TryDest(destX, destY))
                return true;
        }

        return false;
    }

    // Melee: search rings around the nearest spirit
    static constexpr std::array<float, 4> MeleeRings = {4.0f, 6.0f, 9.0f, 13.0f};

    for (float const radius : MeleeRings)
    {
        for (int i = 0; i < ANGLE_STEPS; ++i)
        {
            float const angle = (i * 2.0f * float(M_PI)) / ANGLE_STEPS;
            float const destX = nearestSpirit->GetPositionX() + std::cos(angle) * radius;
            float const destY = nearestSpirit->GetPositionY() + std::sin(angle) * radius;

            if (TryDest(destX, destY))
                return true;
        }
    }

    return false;
}

bool IccLichKingAddsAction::HandleShamblingHorrors(Unit* /*boss*/, bool /*hasPlague*/)
{
    if (bot->getClass() != CLASS_HUNTER)
        return false;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || !IsLkShambling(unit->GetEntry()))
            continue;

        if (botAI->HasAura("Enrage", unit))
        {
            botAI->CastSpell("Tranquilizing Shot", unit);
            return true;
        }
    }

    return false;
}

bool IccLichKingAddsAction::HandleAssistTankAddManagement(Unit* boss, Difficulty diff)
{
    if (!PlayerbotAI::IsAssistTank(bot) || !boss)
        return false;

    // Vile Spirits are alive: yield to HandleVileSpiritMechanics which has the
    // Nitro Boost interception logic. Chasing Raging Spirits while spirits are
    // descending causes the assist tank to drag the raid into the descent path.
    GuidVector const& allNpcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    for (ObjectGuid const& guid : allNpcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && IsLkVileSpirit(unit))
            return false;
    }

    // Below 71%: stun all shamblings until winter starts so they don't
    // shockwave the raid during the transition gap.
    if (boss->HealthBelowPct(72) && boss->HealthAbovePct(70))
    {
        if (!IccBossHasRemorselessWinter(boss))
        {
            GuidVector const& stunTargets = AI_VALUE(GuidVector, "possible targets");
            for (ObjectGuid const& guid : stunTargets)
            {
                Unit* unit = botAI->GetUnit(guid);
                if (!unit || !unit->IsAlive())
                    continue;
                if (!IsLkShambling(unit->GetEntry()))
                    continue;
                if (!unit->HasAura(SPELL_HAMMER_OF_JUSTICE))
                    bot->AddAura(SPELL_HAMMER_OF_JUSTICE, unit);
            }
        }

        return false;
    }

    Position const& holdPos = IsHeroicLk(diff)
        ? ICC_LICH_KING_ASSISTHC_POSITION
        : ICC_LICH_KING_ADDS_POSITION;

    // Categorise visible adds
    GuidVector const& targets = AI_VALUE(GuidVector, "possible targets");

    std::vector<Unit*> addsOnUs;
    std::vector<Unit*> addsElsewhere;

    for (ObjectGuid const& guid : targets)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!IsLkCollectibleAdd(unit))
            continue;

        if (unit->GetVictim() == bot)
            addsOnUs.push_back(unit);
        else
            addsElsewhere.push_back(unit);
    }

    bool const isHeroic = IsHeroicLk(diff);

    // Non-winter Raging Spirit pickup: AT grabs ALL spirits before joining MT.
    if (!IccBossHasRemorselessWinter(boss))
    {
        std::vector<Unit*> looseSpirits;
        std::vector<Unit*> spiritsOnUs;

        for (Unit* add : addsOnUs)
        {
            if (IsLkRagingSpirit(add->GetEntry()))
                spiritsOnUs.push_back(add);
        }

        for (Unit* add : addsElsewhere)
        {
            if (!IsLkRagingSpirit(add->GetEntry()))
                continue;
            if (bot->GetExactDist2d(add) > 60.0f)
                continue;
            looseSpirits.push_back(add);
        }

        if (!looseSpirits.empty() || !spiritsOnUs.empty())
        {
            // Taunt every loose spirit that we can reach
            Unit* nearestLoose = nullptr;
            float nearestLooseDist = FLT_MAX;
            for (Unit* spirit : looseSpirits)
            {
                IccCastClassTaunt(bot, botAI,spirit);
                float const d = bot->GetExactDist2d(spirit);
                if (d < nearestLooseDist)
                {
                    nearestLooseDist = d;
                    nearestLoose = spirit;
                }
            }

            // If any spirit is loose, go fetch the nearest loose one (do not drag yet)
            if (nearestLoose)
            {
                bot->SetTarget(nearestLoose->GetGUID());
                bot->SetFacingToObject(nearestLoose);
                Attack(nearestLoose);

                if (nearestLooseDist > 4.0f)
                {
                    float const dx = nearestLoose->GetPositionX() - bot->GetPositionX();
                    float const dy = nearestLoose->GetPositionY() - bot->GetPositionY();
                    float const len = std::hypot(dx, dy);
                    if (len > 0.1f)
                    {
                        float const step = std::min(7.0f, len - 3.0f);
                        if (step > 0.0f)
                        {
                            float const goalX = bot->GetPositionX() + (dx / len) * step;
                            float const goalY = bot->GetPositionY() + (dy / len) * step;
                            float goalZ = bot->GetPositionZ();
                            bot->UpdateAllowedPositionZ(goalX, goalY, goalZ);
                            // A spirit still on the ring comes to the taunt; the tank does not walk out to it
                            if (DistToLkCenter2d(goalX, goalY) <= LK_PLATFORM_SAFE_RADIUS)
                                MoveTo(bot->GetMapId(), goalX, goalY, goalZ,
                                       false, false, false, true,
                                       MovementPriority::MOVEMENT_FORCED, true, false);
                        }
                    }
                }
                return false;
            }

            // All spirits are on us: drag the pack toward boss
            Unit* nearestOnUs = nullptr;
            float nearestOnUsDist = FLT_MAX;
            for (Unit* spirit : spiritsOnUs)
            {
                float const d = bot->GetExactDist2d(spirit);
                if (d < nearestOnUsDist)
                {
                    nearestOnUsDist = d;
                    nearestOnUs = spirit;
                }
            }

            if (nearestOnUs)
            {
                bot->SetTarget(nearestOnUs->GetGUID());
                bot->SetFacingToObject(nearestOnUs);
                Attack(nearestOnUs);

                if (bot->GetExactDist2d(boss) > 5.0f)
                {
                    float const dx = boss->GetPositionX() - bot->GetPositionX();
                    float const dy = boss->GetPositionY() - bot->GetPositionY();
                    float const len = std::hypot(dx, dy);
                    if (len > 0.1f)
                    {
                        float const step = std::min(5.0f, len - 4.0f);
                        if (step > 0.0f)
                        {
                            float const goalX = bot->GetPositionX() + (dx / len) * step;
                            float const goalY = bot->GetPositionY() + (dy / len) * step;
                            float goalZ = bot->GetPositionZ();
                            bot->UpdateAllowedPositionZ(goalX, goalY, goalZ);
                            MoveTo(bot->GetMapId(), goalX, goalY, goalZ,
                                   false, false, false, true,
                                   MovementPriority::MOVEMENT_FORCED, true, false);
                        }
                    }
                }
                return false;
            }
        }
    }

    // Hold position during phase 1 (boss above 70%)
    if (boss->HealthAbovePct(70))
    {
        if (!isHeroic)
        {
            if (bot->GetExactDist2d(holdPos) > 5.0f)
            {
                MoveTo(bot->GetMapId(), holdPos.GetPositionX(), holdPos.GetPositionY(),
                       holdPos.GetPositionZ(), false, false, false, true,
                       MovementPriority::MOVEMENT_FORCED, true, false);
            }
        }
        else
        {
            Unit* mainTankStep1 = AI_VALUE(Unit*, "main tank");
            if (mainTankStep1 && mainTankStep1->IsAlive())
            {
                float const distToMt = bot->GetExactDist2d(mainTankStep1);

                if (distToMt < 20.0f || distToMt > 30.0f)
                {
                    float const axX = holdPos.GetPositionX() - mainTankStep1->GetPositionX();
                    float const axY = holdPos.GetPositionY() - mainTankStep1->GetPositionY();
                    float const axLen = std::hypot(axX, axY);

                    if (axLen > 0.01f)
                    {
                        float const targetDist = std::max(20.0f, std::min(30.0f, distToMt));
                        float const goalX = mainTankStep1->GetPositionX() + (axX / axLen) * targetDist;
                        float const goalY = mainTankStep1->GetPositionY() + (axY / axLen) * targetDist;
                        MoveTo(bot->GetMapId(), goalX, goalY, holdPos.GetPositionZ(),
                               false, false, false, true,
                               MovementPriority::MOVEMENT_FORCED, true, false);
                    }
                }
            }
        }
    }

    // Taunt loose adds: shamblings first, then others; nearest wins within tier.
    Unit* tauntTargetShambling = nullptr;
    float tauntDistShambling = FLT_MAX;
    Unit* tauntTargetOther = nullptr;
    float tauntDistOther = FLT_MAX;

    for (Unit* add : addsElsewhere)
    {
        float const dist = bot->GetExactDist2d(add);
        if (dist > 30.0f)
            continue;

        if (IsLkShambling(add->GetEntry()))
        {
            if (dist < tauntDistShambling)
            {
                tauntDistShambling = dist;
                tauntTargetShambling = add;
            }
        }
        else if (dist < tauntDistOther)
        {
            tauntDistOther = dist;
            tauntTargetOther = add;
        }
    }

    Unit* tauntTarget = tauntTargetShambling ? tauntTargetShambling : tauntTargetOther;
    if (tauntTarget)
        IccCastClassTaunt(bot, botAI,tauntTarget);

    // No adds at all — stay at hold position
    if (addsOnUs.empty() && addsElsewhere.empty())
        return boss->HealthAbovePct(70);

    // Target priority by mob type (stable, not victim-dependent):
    //   Tier 1 — Shambling Horror
    //   Tier 0 — Ghoul / Raging Spirit / other collectible add
    // Sticky: never switch away from a same-or-higher tier target.
    auto TargetTier = [](Unit* t) -> int
    {
        if (!t || !t->IsAlive())
            return -1;
        if (!IsLkCollectibleAdd(t))
            return -1;
        return IsLkShambling(t->GetEntry()) ? 1 : 0;
    };

    Unit* currentTarget = bot->GetVictim();
    int const currentTier = TargetTier(currentTarget);

    // Current target is a valid add — keep it unless a higher-tier add exists
    if (currentTier >= 0)
    {
        if (currentTier < 1)
        {
            for (Unit* add : addsOnUs)
            {
                if (IsLkShambling(add->GetEntry()))
                {
                    bot->SetTarget(add->GetGUID());
                    bot->SetFacingToObject(add);
                    Attack(add);
                    currentTarget = add;
                    break;
                }
            }
        }

        if (currentTarget)
        {
            bot->SetFacingToObject(currentTarget);
            Attack(currentTarget);
        }
    }
    else
    {
        // Current target is dead/invalid — pick a new one.
        // Prefer adds already on us, then nearby adds within melee reach.
        Unit* bestTarget = nullptr;
        int bestTier = -1;
        float bestDist = FLT_MAX;

        for (Unit* add : addsOnUs)
        {
            int const tier = TargetTier(add);
            if (tier < 0)
                continue;
            float const dist = bot->GetExactDist2d(add);
            if (tier > bestTier || (tier == bestTier && dist < bestDist))
            {
                bestTier = tier;
                bestDist = dist;
                bestTarget = add;
            }
        }

        if (!bestTarget)
        {
            for (Unit* add : addsElsewhere)
            {
                int const tier = TargetTier(add);
                if (tier < 0)
                    continue;
                float const dist = bot->GetExactDist2d(add);
                if (dist > 8.0f)
                    continue;
                if (tier > bestTier || (tier == bestTier && dist < bestDist))
                {
                    bestTier = tier;
                    bestDist = dist;
                    bestTarget = add;
                }
            }
        }

        if (bestTarget)
        {
            bot->SetTarget(bestTarget->GetGUID());
            bot->SetFacingToObject(bestTarget);
            Attack(bestTarget);
        }
    }

    // Face the nearest high-priority add (even when not actively attacking)
    {
        Unit* faceTarget = nullptr;
        int faceTier = -1;
        float faceDist = FLT_MAX;

        auto const& faceList = addsOnUs.empty() ? addsElsewhere : addsOnUs;
        for (Unit* add : faceList)
        {
            int const tier = TargetTier(add);
            if (tier < 0)
                continue;
            float const dist = bot->GetExactDist2d(add);
            if (tier > faceTier || (tier == faceTier && dist < faceDist))
            {
                faceTier = tier;
                faceDist = dist;
                faceTarget = add;
            }
        }

        if (faceTarget)
            bot->SetFacingToObject(faceTarget);
    }

    // Heroic: rotate any Shambling that is facing the MT
    if (isHeroic && !addsOnUs.empty())
    {
        Unit* mainTank = AI_VALUE(Unit*, "main tank");
        if (mainTank && mainTank->IsAlive())
        {
            Unit* worstShambling = nullptr;
            float worstDot = -2.0f;

            for (Unit* add : addsOnUs)
            {
                if (!IsLkShambling(add->GetEntry()))
                    continue;

                float const toMtX = mainTank->GetPositionX() - add->GetPositionX();
                float const toMtY = mainTank->GetPositionY() - add->GetPositionY();
                float const toMtLen = std::hypot(toMtX, toMtY);
                if (toMtLen < 0.01f)
                    continue;

                float const dot = (std::cos(add->GetOrientation()) * toMtX +
                                   std::sin(add->GetOrientation()) * toMtY) / toMtLen;
                if (dot > worstDot)
                {
                    worstDot = dot;
                    worstShambling = add;
                }
            }

            // dot > 0.3: Shambling is facing toward MT — reposition to turn it away
            if (worstShambling && worstDot > 0.3f)
            {
                float const axisX = worstShambling->GetPositionX() - mainTank->GetPositionX();
                float const axisY = worstShambling->GetPositionY() - mainTank->GetPositionY();
                float const axisLen = std::hypot(axisX, axisY);

                if (axisLen > 0.01f)
                {
                    float const goalX = worstShambling->GetPositionX() + (axisX / axisLen) * 5.0f;
                    float const goalY = worstShambling->GetPositionY() + (axisY / axisLen) * 5.0f;

                    if (std::hypot(goalX - bot->GetPositionX(), goalY - bot->GetPositionY()) > 1.0f)
                    {
                        MoveTo(bot->GetMapId(), goalX, goalY, bot->GetPositionZ(),
                               false, false, false, true,
                               MovementPriority::MOVEMENT_COMBAT, true, false);
                    }
                }
            }
        }
    }

    return false;
}

bool IccLichKingAddsAction::HandleMeleePositioning(Unit* boss, bool hasPlague, Difficulty diff)
{
    if (!boss || !PlayerbotAI::IsMelee(bot) || PlayerbotAI::IsAssistTank(bot) ||
        boss->HealthBelowPct(71) || hasPlague || IsHeroicLk(diff))
        return false;

    // The fixed spot only works while the boss stands on it. A player tank, or a bot tank the boss is not hitting,
    // can hold the boss elsewhere: then follow the boss, not the spot. A bot already in reach of the boss is left
    // alone too, so it is not pulled out of range while the main tank walks the boss onto the spot (#317).
    static constexpr float BOSS_ON_SPOT = 5.0f;
    bool const isMainTank = PlayerbotAI::IsMainTank(bot);
    bool offSpot = false;
    if (!isMainTank)
    {
        float const bossToSpot = boss->GetExactDist2d(ICC_LICH_KING_MELEE_POSITION.GetPositionX(),
                                                      ICC_LICH_KING_MELEE_POSITION.GetPositionY());
        offSpot = bossToSpot > BOSS_ON_SPOT;
        LogLkPhase1SpotState(bot, "melee", offSpot, bossToSpot);
    }

    float const distToPos = bot->GetDistance(ICC_LICH_KING_MELEE_POSITION);
    if (distToPos <= 6.0f)
        return false;

    if (!isMainTank)
    {
        if (offSpot || bot->IsWithinMeleeRange(boss))
            return false;

        MoveTo(bot->GetMapId(),
               ICC_LICH_KING_MELEE_POSITION.GetPositionX(),
               ICC_LICH_KING_MELEE_POSITION.GetPositionY(),
               ICC_LICH_KING_MELEE_POSITION.GetPositionZ(),
               false, false, false, true,
               MovementPriority::MOVEMENT_FORCED, true, false);
        return true;
    }

    // Main tank: step toward position in 3-yard increments to avoid overshooting
    if (boss->GetVictim() != bot)
        return false;

    float const dx = ICC_LICH_KING_MELEE_POSITION.GetPositionX() - bot->GetPositionX();
    float const dy = ICC_LICH_KING_MELEE_POSITION.GetPositionY() - bot->GetPositionY();
    float const len = std::hypot(dx, dy);
    if (len < 0.1f)
        return false;

    float const step = std::min(3.0f, len - 1.0f);
    if (step <= 0.0f)
    {
        MoveTo(bot->GetMapId(),
               ICC_LICH_KING_MELEE_POSITION.GetPositionX(),
               ICC_LICH_KING_MELEE_POSITION.GetPositionY(),
               bot->GetPositionZ(),
               false, false, false, true,
               MovementPriority::MOVEMENT_FORCED, true, false);
        return true;
    }

    MoveTo(bot->GetMapId(),
           bot->GetPositionX() + (dx / len) * step,
           bot->GetPositionY() + (dy / len) * step,
           bot->GetPositionZ(),
           false, false, false, true,
           MovementPriority::MOVEMENT_FORCED, true, false);

    return true;
}

bool IccLichKingAddsAction::HandleMainTankTargeting(Unit* boss, Difficulty diff)
{
    if (!PlayerbotAI::IsMainTank(bot) || !boss)
        return false;

    if (boss->GetVictim() == bot)
        return false;

    // Non-winter Raging Spirit case: stay on boss only when an assist tank is alive
    // to take the spirit. If AT is dead, fall through so MT can swap.
    if (!IccBossHasRemorselessWinter(boss))
    {
        GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
        bool spiritAlive = false;
        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (unit && unit->IsAlive() && IsLkRagingSpirit(unit->GetEntry()))
            {
                spiritAlive = true;
                break;
            }
        }

        if (spiritAlive)
        {
            bool assistTankAlive = false;
            if (Group* group = bot->GetGroup())
            {
                for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
                {
                    Player* member = itr->GetSource();
                    if (member && member->IsAlive() && member != bot &&
                        PlayerbotAI::IsAssistTank(member))
                    {
                        assistTankAlive = true;
                        break;
                    }
                }
            }

            if (assistTankAlive)
            {
                bot->SetTarget(boss->GetGUID());
                bot->SetFacingToObject(boss);
                Attack(boss);
                return true;
            }
        }
    }

    if (!IsHeroicLk(diff) || boss->HealthBelowPct(71))
        return false;

    bot->SetTarget(boss->GetGUID());
    bot->SetFacingToObject(boss);
    Attack(boss);

    return true;
}

bool IccLichKingAddsAction::HandleNonTankHeroicPositioning(Unit* boss, Difficulty diff, bool hasPlague)
{
    if (PlayerbotAI::IsTank(bot) || !boss || !IsHeroicLk(diff))
        return false;

    if (boss->HealthBelowPct(71) || hasPlague)
        return false;

    Unit* mainTank = AI_VALUE(Unit*, "main tank");
    if (!mainTank)
        return false;

    float const distToTank = bot->GetDistance2d(mainTank);

    if (bot->getClass() == CLASS_HUNTER)
    {
        // Hunters stay within 10 yd of MT but away from the assist tank position
        if (distToTank > 10.0f)
        {
            float goalX = mainTank->GetPositionX();
            float goalY = mainTank->GetPositionY();

            float const atDx = ICC_LICH_KING_ASSISTHC_POSITION.GetPositionX() - mainTank->GetPositionX();
            float const atDy = ICC_LICH_KING_ASSISTHC_POSITION.GetPositionY() - mainTank->GetPositionY();
            float const atLen = std::hypot(atDx, atDy);
            if (atLen > 0.01f)
            {
                goalX -= (atDx / atLen) * 8.0f;
                goalY -= (atDy / atLen) * 8.0f;
            }

            MoveTo(bot->GetMapId(), goalX, goalY, bot->GetPositionZ(),
                   false, false, false, true,
                   MovementPriority::MOVEMENT_FORCED, true, false);
            return true;
        }
    }
    else
    {
        // Everyone else stacks on main tank
        if (distToTank > 3.0f)
        {
            MoveTo(bot->GetMapId(), mainTank->GetPositionX(), mainTank->GetPositionY(),
                   bot->GetPositionZ(), false, false, false, true,
                   MovementPriority::MOVEMENT_FORCED, true, false);
            return true;
        }
    }

    return false;
}

bool IccLichKingAddsAction::HandleRangedPositioning(Unit* boss, bool hasPlague, Difficulty diff)
{
    if (!boss || !PlayerbotAI::IsRanged(bot) || boss->HealthBelowPct(71) ||
        hasPlague || IsHeroicLk(diff))
        return false;

    // Same as melee (#317): when the boss is held out of casting range of the spot, use the normal ranged approach.
    static constexpr float BOSS_IN_CAST_RANGE = 30.0f;
    float const bossToSpot = boss->GetExactDist2d(ICC_LICH_KING_RANGED_POSITION.GetPositionX(),
                                                  ICC_LICH_KING_RANGED_POSITION.GetPositionY());
    bool const offSpot = bossToSpot > BOSS_IN_CAST_RANGE;
    LogLkPhase1SpotState(bot, "ranged", offSpot, bossToSpot);
    if (offSpot)
        return false;

    if (bot->GetDistance(ICC_LICH_KING_RANGED_POSITION) > 2.0f)
    {
        MoveTo(bot->GetMapId(),
               ICC_LICH_KING_RANGED_POSITION.GetPositionX(),
               ICC_LICH_KING_RANGED_POSITION.GetPositionY(),
               ICC_LICH_KING_RANGED_POSITION.GetPositionZ(),
               false, false, false, true,
               MovementPriority::MOVEMENT_FORCED, true, false);
        return true;
    }

    return false;
}

bool IccLichKingAddsAction::HandleCenterStacking(Unit* boss, Difficulty diff)
{
    if (!boss || !boss->HealthBelowPct(67) || IccBossHasRemorselessWinter(boss))
        return false;

    // Defile target: let HandleDefileMechanics() handle movement
    // (perpendicular run). Don't override with slot/center movement.
    auto const& defileInfo = IcecrownHelpers::IccState(bot->GetInstanceId()).defileCast;
    if (!defileInfo.targetGuid.IsEmpty() &&
        getMSTimeDiff(defileInfo.castTime, getMSTime()) <= 3000 &&
        defileInfo.targetGuid == bot->GetGUID())
    {
        return false;
    }

    // Marked Val'kyrs (Skull/Cross/Star) are being kited by assist - bots
    // assigned to them must not be locked to the center stack.
    if (Group* group = bot->GetGroup())
    {
        static constexpr std::array<uint8, 3> ValkyrIcons = {RtiTargetValue::skullIndex, RtiTargetValue::crossIndex,
                                                             RtiTargetValue::starIndex};
        for (uint8 const iconIdx : ValkyrIcons)
        {
            Unit* marked = botAI->GetUnit(group->GetTargetIcon(iconIdx));
            if (marked && marked->IsAlive() && IsLkValkyr(marked))
                return false;
        }
    }

    static constexpr float HUNTER_DISTANCE = 8.0f;
    static constexpr float OTHER_DISTANCE = 5.0f;
    // Worst-case stack radius: hunters sit furthest out, plus safety margin.
    // Defile reach = dist - radius; unsafe if reach < stack + safety.
    static constexpr float STACK_SAFETY = 3.0f;
    static constexpr float STACK_DEFILE_BUFFER = HUNTER_DISTANCE + STACK_SAFETY;

    bool const lastPhase   = boss->HealthBelowPct(37);
    bool const spiritPhase = boss->HealthBelowPct(43) && boss->HealthAbovePct(37);

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    std::vector<Unit*> defiles;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;

        if (IsLkRagingSpirit(unit->GetEntry()) || IsLkVileSpirit(unit) ||
            IsIceSphere(unit->GetEntry()))
            return false;

        if (unit->GetEntry() == DEFILE_NPC_ID)
            defiles.push_back(unit);
    }

    Position dest;
    if (spiritPhase || lastPhase)
    {
        // Phase 3: pick the safe vile-spirit slot closest to the bot.
        Position const slots[3] = {
            ICC_LK_VILE_SPIRIT1_POSITION,
            ICC_LK_VILE_SPIRIT2_POSITION,
            ICC_LK_VILE_SPIRIT3_POSITION,
        };

        auto IsSlotSafe = [&](Position const& slot) -> bool
        {
            for (Unit const* defile : defiles)
            {
                float const radius = GetDefileEffectiveRadius(defile, diff);
                float const d = std::hypot(slot.GetPositionX() - defile->GetPositionX(),
                                           slot.GetPositionY() - defile->GetPositionY());
                if (d < radius + STACK_DEFILE_BUFFER)
                    return false;
            }
            return true;
        };

        // Among safe slots (0 and 2), pick the one closest to the group
        // centroid. Centroid is identical for every bot in the raid so all
        // bots converge on the same anchor. Cached per boss GUID for 2s to
        // dampen flicker if defile state shifts between ticks.
        auto& s_stackChoice = IcecrownHelpers::IccState(boss->GetInstanceId()).mtStackChoice;
        static constexpr uint32 STACK_CHOICE_TTL_MS = 2000;
        ObjectGuid const stackKey = boss->GetGUID();

        uint32 const now = getMSTime();
        int chosen = -1;
        auto cacheIt = s_stackChoice.find(stackKey);
        if (cacheIt != s_stackChoice.end() &&
            getMSTimeDiff(cacheIt->second.evaluatedMs, now) < STACK_CHOICE_TTL_MS)
        {
            chosen = cacheIt->second.slotIdx;
        }
        else
        {
            Position const centroid = ComputeGroupCentroid(bot);
            float bestDist = std::numeric_limits<float>::max();
            for (int const i : {0, 2})
            {
                if (!IsSlotSafe(slots[i]))
                    continue;

                float const d = std::hypot(centroid.GetPositionX() - slots[i].GetPositionX(),
                                           centroid.GetPositionY() - slots[i].GetPositionY());
                if (d < bestDist)
                {
                    bestDist = d;
                    chosen = i;
                }
            }

            // #260: hysteresis. The two edge slots are 70+ yards apart and the raid centroid sits near the
            // middle while it travels, so a plain "nearest slot" flipped every 2 s and sent the raid and the
            // main tank back across the platform. Keep the previous slot while it is safe and not much
            // farther than the best one.
            static constexpr float STACK_SWITCH_MARGIN = 15.0f;
            if (cacheIt != s_stackChoice.end() && cacheIt->second.slotIdx >= 0 && chosen >= 0 &&
                chosen != cacheIt->second.slotIdx && IsSlotSafe(slots[cacheIt->second.slotIdx]))
            {
                int const prev = cacheIt->second.slotIdx;
                float const prevDist = std::hypot(centroid.GetPositionX() - slots[prev].GetPositionX(),
                                                  centroid.GetPositionY() - slots[prev].GetPositionY());
                if (prevDist <= bestDist + STACK_SWITCH_MARGIN)
                    chosen = prev;
            }

            s_stackChoice[stackKey] = {now, chosen};
        }

        if (chosen < 0)
            return false;

        dest = slots[chosen];
    }
    else
    {
        // Phase 2: stack on platform center if it's safe from defiles.
        for (Unit const* defile : defiles)
        {
            float const radius = GetDefileEffectiveRadius(defile, diff);
            float const d = std::hypot(
                defile->GetPositionX() - ICC_LICH_KING_CENTER_POSITION.GetPositionX(),
                defile->GetPositionY() - ICC_LICH_KING_CENTER_POSITION.GetPositionY());
            if (d < radius + STACK_DEFILE_BUFFER)
                return false;
        }
        dest = ICC_LICH_KING_CENTER_POSITION;
    }

    // Main tank only moves to the stack point if he's still the boss's victim.
    if (PlayerbotAI::IsMainTank(bot) && boss->GetVictim() != bot)
        return false;

    float const distToDest = bot->GetDistance2d(dest.GetPositionX(), dest.GetPositionY());
    float const threshold = (bot->getClass() == CLASS_HUNTER) ? HUNTER_DISTANCE : OTHER_DISTANCE;
    if (distToDest <= threshold)
        return false;

    auto const [stepX, stepY] = DefileAwareStep(dest.GetPositionX(), dest.GetPositionY(), defiles, diff);
    float stepZ = dest.GetPositionZ();
    bot->UpdateAllowedPositionZ(stepX, stepY, stepZ);

    MoveTo(bot->GetMapId(), stepX, stepY, stepZ,
           false, false, false, true,
           MovementPriority::MOVEMENT_FORCED, true, false);
    return true;
}

bool IccLichKingAddsAction::HandleDefileMechanics(Unit* boss, Difficulty diff)
{
    if (!boss)
        return false;

    static constexpr float SAFETY_MARGIN = 3.0f;
    static constexpr float MOVE_DISTANCE = 5.0f;
    static constexpr float FIXED_Z = 840.857f;
    static constexpr float MAX_HEIGHT_DIFF = 5.0f;
    static constexpr int ANGLE_TESTS = 16;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    std::vector<Unit*> defiles;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && unit->GetEntry() == DEFILE_NPC_ID)
            defiles.push_back(unit);
    }

    if (!defiles.empty())
    {
        float const botX = bot->GetPositionX();
        float const botY = bot->GetPositionY();

        bool needToMove = false;
        for (Unit const* defile : defiles)
        {
            float const radius = GetDefileEffectiveRadius(defile, diff);
            float const dist = std::hypot(botX - defile->GetPositionX(),
                                          botY - defile->GetPositionY());
            if (dist < radius + SAFETY_MARGIN)
            {
                needToMove = true;
                break;
            }
        }

        if (needToMove)
        {
            float bestScore = 0.0f;
            float bestAngle = 0.0f;
            bool found = false;

            for (int i = 0; i < ANGLE_TESTS; ++i)
            {
                float const angle = i * float(M_PI) / 8.0f;
                float const testX = botX + MOVE_DISTANCE * std::cos(angle);
                float const testY = botY + MOVE_DISTANCE * std::sin(angle);
                float testZ = FIXED_Z;

                bot->UpdateAllowedPositionZ(testX, testY, testZ);

                if (!bot->IsWithinLOS(testX, testY, testZ) ||
                    std::abs(testZ - bot->GetPositionZ()) >= MAX_HEIGHT_DIFF)
                    continue;

                float minDefileDist = std::numeric_limits<float>::max();
                for (Unit const* defile : defiles)
                {
                    float const d = std::hypot(testX - defile->GetPositionX(),
                                               testY - defile->GetPositionY());
                    minDefileDist = std::min(minDefileDist, d);
                }

                float const bossProximity = 100.0f - std::min(100.0f, boss->GetDistance2d(testX, testY));
                float const score = minDefileDist + bossProximity * 0.5f;

                if (score > bestScore)
                {
                    bestScore = score;
                    bestAngle = angle;
                    found = true;
                }
            }

            if (found)
            {
                float moveX = botX + MOVE_DISTANCE * std::cos(bestAngle);
                float moveY = botY + MOVE_DISTANCE * std::sin(bestAngle);
                float moveZ = FIXED_Z;

                bot->CastStop();
                bot->UpdateAllowedPositionZ(moveX, moveY, moveZ);
                MoveTo(bot->GetMapId(), moveX, moveY, moveZ,
                       false, false, false, true, MovementPriority::MOVEMENT_FORCED);
                return true;
            }
        }
    }

    if (!boss->HasUnitState(UNIT_STATE_CASTING) || !boss->FindCurrentSpellBySpellId(DEFILE_CAST_ID))
        return false;

    // Boss casting Defile — only the targeted player runs out. Target is
    // stamped by IccLichKingListenerScript at OnSpellPrepare time (cast start).
    auto const& info = IcecrownHelpers::IccState(bot->GetInstanceId()).defileCast;
    if (info.targetGuid.IsEmpty() || getMSTimeDiff(info.castTime, getMSTime()) > 3000)
        return false;

    Player* target = ObjectAccessor::FindPlayer(info.targetGuid);
    if (!target || !target->IsAlive())
        return false;

    // Main tank yells once per cast.
    uint32& lastYellMs = IcecrownHelpers::IccState(bot->GetInstanceId()).lkLastYellMs;
    if (PlayerbotAI::IsMainTank(bot) && info.castTime != lastYellMs)
    {
        botAI->Yell("Defile on " + target->GetName() + " - move to the edge!");
        lastYellMs = info.castTime;
    }

    if (!target->HasAura(SPELL_NITRO_BOOSTS))
        target->AddAura(SPELL_NITRO_BOOSTS, target);

    // Real players run themselves; only the targeted bot moves.
    if (target != bot)
        return false;

    // During Vile Spirit phase, run perpendicular (left/right) to the line from
    // spirit centroid -> this bot, so defile drops sideways instead of into the
    // raid stack or into the spirit cluster.
    float spiritSumX = 0.0f;
    float spiritSumY = 0.0f;
    uint32 spiritCount = 0;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || !IsLkVileSpirit(unit))
            continue;
        spiritSumX += unit->GetPositionX();
        spiritSumY += unit->GetPositionY();
        ++spiritCount;
    }

    float baseAngle;
    if (spiritCount > 0)
    {
        float const cx = spiritSumX / spiritCount;
        float const cy = spiritSumY / spiritCount;
        float const sx = bot->GetPositionX() - cx;
        float const sy = bot->GetPositionY() - cy;
        float const sLen = std::hypot(sx, sy);
        if (sLen < 0.01f)
            baseAngle = (bot->GetGUID().GetCounter() % 16) * (float(M_PI) / 8.0f);
        else
        {
            float const radial = std::atan2(sy, sx);
            // Pick left or right perpendicular based on bot GUID for stable choice
            float const sign = (bot->GetGUID().GetCounter() & 1) ? 1.0f : -1.0f;
            baseAngle = radial + sign * (float(M_PI) / 2.0f);
        }
    }
    else
    {
        Position centroid = ComputeGroupCentroid(bot);
        float const dx = bot->GetPositionX() - centroid.GetPositionX();
        float const dy = bot->GetPositionY() - centroid.GetPositionY();
        float const len = std::hypot(dx, dy);
        if (len < 0.01f)
            baseAngle = (bot->GetGUID().GetCounter() % 16) * (float(M_PI) / 8.0f);
        else
            baseAngle = std::atan2(dy, dx);
    }

    // Reject candidates landing inside any defile (radius from grow stacks).
    auto IsSafeFromDefiles = [&](float x, float y) -> bool
    {
        for (Unit const* defile : defiles)
        {
            float const radius = GetDefileEffectiveRadius(defile, diff);
            float const d = std::hypot(x - defile->GetPositionX(),
                                       y - defile->GetPositionY());
            if (d < radius + SAFETY_MARGIN)
                return false;
        }
        return true;
    };

    // Try base direction first, then fan out in +/- 22.5 deg increments.
    float destX = 0.0f;
    float destY = 0.0f;
    bool found = false;
    for (int offset = 0; offset <= 8 && !found; ++offset)
    {
        for (int dir : {-1, 1})
        {
            if (offset == 0 && dir > 0)
                continue;

            float const angle = baseAngle + dir * offset * float(M_PI) / 8.0f;
            float const tx = bot->GetPositionX() + 10.0f * std::cos(angle);
            float const ty = bot->GetPositionY() + 10.0f * std::sin(angle);
            if (!IsSafeFromDefiles(tx, ty))
                continue;

            destX = tx;
            destY = ty;
            found = true;
            break;
        }
    }

    if (!found)
        return false;

    float destZ = bot->GetPositionZ();
    bot->UpdateAllowedPositionZ(destX, destY, destZ);

    bot->CastStop();
    MoveTo(bot->GetMapId(), destX, destY, destZ,
           false, false, false, true, MovementPriority::MOVEMENT_FORCED);
    return true;
}

bool IccLichKingAddsAction::HandleValkyrMechanics(Difficulty diff)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "the lich king");
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    std::vector<Unit*> grabbingValkyrs;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || !IsLkValkyr(unit))
            continue;

        // Heroic: only target Val'kyrs above 49% health
        bool const isGrabbing = unit->HasAura(SPELL_HARVEST_SOUL_VALKYR) &&
                                (!IsHeroicLk(diff) || unit->HealthAbovePct(49));

        if (isGrabbing)
            grabbingValkyrs.push_back(unit);
    }

    // Marked Val'kyrs the bot cannot see (no line of sight) still count: otherwise such a bot is sent
    // back to the boss below while its RTI points at the Val'kyr, and the two keep switching it.
    for (IccBucketMarker const& marker : ICC_BUCKET_MARKERS)
    {
        Unit* marked = botAI->GetUnit(group->GetTargetIcon(marker.icon));
        if (!marked || !marked->IsAlive() || !IsLkValkyr(marked) || !marked->HasAura(SPELL_HARVEST_SOUL_VALKYR) ||
            (IsHeroicLk(diff) && !marked->HealthAbovePct(49)))
            continue;

        if (std::find(grabbingValkyrs.begin(), grabbingValkyrs.end(), marked) == grabbingValkyrs.end())
            grabbingValkyrs.push_back(marked);
    }

    // No active valkyrs — reset bots still targeting an excluded valkyr
    if (grabbingValkyrs.empty() || (boss && boss->HealthBelowPct(40)))
    {
        Unit* currentTarget = bot->GetVictim();
        if (currentTarget && IsLkValkyr(currentTarget) && boss)
        {
            bot->SetTarget(boss->GetGUID());
            context->GetValue<std::string>("rti")->Set("skull");
        }
        return false;
    }

    if (PlayerbotAI::IsMainTank(bot))
        return false;

    // Defile target: let HandleDefileMechanics() handle movement
    // (perpendicular run). Don't override with Val'kyr chase.
    auto const& defileInfo = IcecrownHelpers::IccState(bot->GetInstanceId()).defileCast;
    if (!defileInfo.targetGuid.IsEmpty() && getMSTimeDiff(defileInfo.castTime, getMSTime()) <= 3000 &&
        defileInfo.targetGuid == bot->GetGUID())
        return false;

    HandleValkyrMarking(grabbingValkyrs, diff);

    // true only when the bot has just switched to its Val'kyr (see HandleValkyrAssignment)
    return HandleValkyrAssignment(grabbingValkyrs);
}

bool IccLichKingAddsAction::HandleValkyrMarking(std::vector<Unit*> const& grabbingValkyrs,
                                                 Difficulty diff)
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    std::vector<Unit*> sorted = grabbingValkyrs;
    std::sort(sorted.begin(), sorted.end(),
              [](Unit* a, Unit* b) { return a->GetGUID() < b->GetGUID(); });

    static constexpr std::array<uint8, 3> Icons = {RtiTargetValue::skullIndex, RtiTargetValue::crossIndex,
                                                   RtiTargetValue::starIndex};

    // Heroic: clear stale markers for Val'kyrs no longer grabbing or at wrong Z
    if (IsHeroicLk(diff))
    {
        for (uint8 const iconIdx : Icons)
        {
            Unit* marked = botAI->GetUnit(group->GetTargetIcon(iconIdx));
            if (!marked || !IsLkValkyr(marked))
                continue;

            bool const stale = !marked->HasAura(SPELL_HARVEST_SOUL_VALKYR) ||
                               std::abs(marked->GetPositionZ() - bot->GetPositionZ()) > 5.0f;
            if (stale)
                group->SetTargetIcon(iconIdx, bot->GetGUID(), ObjectGuid::Empty);
        }
    }

    // Clear icon slots beyond the current Val'kyr count
    for (size_t i = sorted.size(); i < Icons.size(); ++i)
    {
        if (!group->GetTargetIcon(Icons[i]).IsEmpty())
            group->SetTargetIcon(Icons[i], bot->GetGUID(), ObjectGuid::Empty);
    }

    // Assign an icon to each active Val'kyr. A grabbing Val'kyr outranks a Raging Spirit: in 10-man
    // there is only one Val'kyr and only the skull is left for it (cross/star are cleared above), so
    // leaving the skull on a spirit left the Val'kyr unmarked and the bots never hit it. Once no
    // Val'kyr is grabbing, Execute() hands the skull back to the nearest spirit.
    for (size_t i = 0; i < sorted.size() && i < Icons.size(); ++i)
    {
        uint8 const iconIdx = Icons[i];
        Unit* marked = botAI->GetUnit(group->GetTargetIcon(iconIdx));
        if (!marked || marked != sorted[i])
            group->SetTargetIcon(iconIdx, bot->GetGUID(), sorted[i]->GetGUID());
    }

    return true;
}

bool IccLichKingAddsAction::HandleValkyrAssignment(std::vector<Unit*> const& grabbingValkyrs)
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    Unit* boss = AI_VALUE2(Unit*, "find target", "the lich king");
    if (boss && boss->HealthBelowPct(40))
        return false;

    std::vector<Unit*> valid;
    for (Unit* valkyr : grabbingValkyrs)
    {
        if (valkyr && valkyr->IsAlive() && valkyr->HasAura(SPELL_HARVEST_SOUL_VALKYR))
            valid.push_back(valkyr);
    }

    if (valid.empty())
        return false;

    std::sort(valid.begin(), valid.end(),
              [](Unit* a, Unit* b) { return a->GetGUID() < b->GetGUID(); });

    // Build sorted list of non-main-tank members for deterministic assignment
    std::vector<Player*> assistMembers;
    for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
    {
        Player* member = itr->GetSource();
        if (member && !PlayerbotAI::IsMainTank(member))
            assistMembers.push_back(member);
    }

    if (assistMembers.empty())
        return false;

    std::sort(assistMembers.begin(), assistMembers.end(),
              [](Player* a, Player* b) { return a->GetGUID() < b->GetGUID(); });

    auto const it = std::find(assistMembers.begin(), assistMembers.end(), bot);
    if (it == assistMembers.end())
        return false;

    size_t const myIndex = std::distance(assistMembers.begin(), it);
    auto const groupSizes = IccBalancedGroupSizes(assistMembers.size(), valid.size());
    size_t const valkyrIndex = IccAssignedBucketIndex(myIndex, groupSizes);

    if (valkyrIndex >= valid.size())
        return false;

    Unit* myValkyr = valid[valkyrIndex];

    // The bot's RTI must name the icon that really sits on its Val'kyr: "dps target" is resolved from
    // the RTI, and if it points at another unit (a Raging Spirit still under the skull) "dps assist"
    // switches the bot straight back every tick and the Val'kyr takes almost no damage.
    char const* rtiName = IccRtiNameForBucket(valkyrIndex);
    for (IccBucketMarker const& marker : ICC_BUCKET_MARKERS)
    {
        if (group->GetTargetIcon(marker.icon) == myValkyr->GetGUID())
        {
            rtiName = marker.rti;
            break;
        }
    }
    context->GetValue<std::string>("rti")->Set(rtiName);

    // true only on the tick the bot switches to its Val'kyr: Execute() then stops there, so no later
    // handler (or "dps assist" in the same tick) can pull it away. Returning true on every tick would
    // stop the engine before any spell is cast.
    bool const switching = bot->GetVictim() != myValkyr;
    bool const attacked = Attack(myValkyr);

    Difficulty const diff = bot->GetRaidDifficulty();
    if (sPlayerbotAIConfig.EnableICCBuffs && IsHeroicLk(diff) &&
        !myValkyr->HasAura(SPELL_HAMMER_OF_JUSTICE))
        bot->AddAura(SPELL_HAMMER_OF_JUSTICE, myValkyr);

    ApplyCCToValkyr(myValkyr);

    return switching && attacked;
}

std::pair<float, float> IccLichKingAddsAction::DefileAwareStep(float tx, float ty,
                                                       std::vector<Unit*> const& defiles,
                                                       Difficulty diff)
{
    float const px = bot->GetPositionX();
    float const py = bot->GetPositionY();
    float const ddx = tx - px;
    float const ddy = ty - py;
    float const fullLen = std::hypot(ddx, ddy);
    if (fullLen < 0.01f)
        return {tx, ty};

    static constexpr float STEP_DISTANCE = 10.0f;
    static constexpr float MARGIN = 2.0f;
    static constexpr int SAMPLES = 5;

    auto PathSafe = [&](float ex, float ey) -> bool
    {
        for (int s = 1; s <= SAMPLES; ++s)
        {
            float const t = float(s) / float(SAMPLES);
            float const sx = px + (ex - px) * t;
            float const sy = py + (ey - py) * t;
            for (Unit const* defile : defiles)
            {
                float const radius = GetDefileEffectiveRadius(defile, diff);
                float const d = std::hypot(sx - defile->GetPositionX(), sy - defile->GetPositionY());
                if (d < radius + MARGIN)
                    return false;
            }
        }
        return true;
    };

    float const stepLen = std::min(STEP_DISTANCE, fullLen);
    float const baseAngle = std::atan2(ddy, ddx);

    for (int offset = 0; offset <= 8; ++offset)
    {
        for (int dir : {-1, 1})
        {
            if (offset == 0 && dir > 0)
                continue;
            float const angle = baseAngle + dir * offset * float(M_PI) / 8.0f;
            float const ex = px + stepLen * std::cos(angle);
            float const ey = py + stepLen * std::sin(angle);
            if (PathSafe(ex, ey))
                return {ex, ey};
        }
    }

    return {tx, ty};
}

// One [LK323] line per bot per 10 s while a Vile Spirit chases it (#323). Map threads update bots of different
// raids in parallel, hence the lock; the map only grows with bots that were ever chased.
static bool IsLkKiteLogDue(ObjectGuid guid)
{
    static constexpr uint32 KITE_LOG_INTERVAL_MS = 10000;
    static std::mutex lock;
    static std::unordered_map<ObjectGuid, uint32> lastLogMs;

    uint32 const now = getMSTime();
    std::lock_guard<std::mutex> guard(lock);
    auto const [it, inserted] = lastLogMs.try_emplace(guid, now);
    if (!inserted)
    {
        if (getMSTimeDiff(it->second, now) < KITE_LOG_INTERVAL_MS)
            return false;
        it->second = now;
    }
    return true;
}

bool IccLichKingAddsAction::HandleVileSpiritMechanics()
{
    static constexpr float ARRIVE_TOLERANCE = 4.0f;

    // Defile target: let HandleDefileMechanics() handle movement
    // (perpendicular run). Don't override with spirit chase or slot
    // movement.
    auto const& defileInfo = IcecrownHelpers::IccState(bot->GetInstanceId()).defileCast;
    if (!defileInfo.targetGuid.IsEmpty() && getMSTimeDiff(defileInfo.castTime, getMSTime()) <= 3000 &&
        defileInfo.targetGuid == bot->GetGUID())
        return false;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    uint32 spiritCount = 0;
    std::vector<Unit*> spirits;
    std::vector<Unit*> defiles;

    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;

        if (IsLkVileSpirit(unit))
        {
            ++spiritCount;
            spirits.push_back(unit);
        }
        else if (unit->GetEntry() == DEFILE_NPC_ID)
        {
            defiles.push_back(unit);
        }
    }

    static const Position slots[3] = {
        ICC_LK_VILE_SPIRIT1_POSITION,
        ICC_LK_VILE_SPIRIT2_POSITION,
        ICC_LK_VILE_SPIRIT3_POSITION,
    };

    // Shared raid-wide slot choice. All bots converge on the same position so
    // they stay stacked. Reset when no spirits are alive. Keyed per-instance to
    // avoid cross-instance pollution when multiple ICCs run simultaneously.
    IcecrownHelpers::IccInstanceState& st = IcecrownHelpers::IccState(bot->GetInstanceId());
    int& sharedSlot = st.lkSharedSlot;

    if (spiritCount == 0)
    {
        // Remember last good slot and hold bots there for a few seconds so they
        // don't revert to tank-following between waves (paravoz effect).
        if (sharedSlot >= 0 && sharedSlot < 3)
        {
            st.lkVileLastGoodSlot = sharedSlot;
            st.lkVileSlotHoldUntilMs = getMSTime() + 6000;
        }
        sharedSlot = -1;
        if (getMSTime() < st.lkVileSlotHoldUntilMs && st.lkVileLastGoodSlot >= 0)
        {
            Position const& holdPos = slots[st.lkVileLastGoodSlot];
            if (bot->GetDistance2d(holdPos.GetPositionX(), holdPos.GetPositionY()) > ARRIVE_TOLERANCE)
                return MoveTo(bot->GetMapId(), holdPos.GetPositionX(), holdPos.GetPositionY(),
                              holdPos.GetPositionZ(), false, false, false, true,
                              MovementPriority::MOVEMENT_FORCED);
        }
        return false;
    }

    Difficulty const diff = bot->GetRaidDifficulty();
    auto IsSlotSafeFromDefile = [&](Position const& slot) -> bool
    {
        static constexpr float SAFETY_MARGIN = 2.0f;
        for (Unit const* defile : defiles)
        {
            float const radius = GetDefileEffectiveRadius(defile, diff);
            float const d =
                std::hypot(slot.GetPositionX() - defile->GetPositionX(), slot.GetPositionY() - defile->GetPositionY());
            if (d < radius + SAFETY_MARGIN)
                return false;
        }
        return true;
    };

    static constexpr float SPIRIT_NEAR_SLOT = 15.0f;
    auto IsSlotSafeFromSpirits = [&](Position const& slot) -> bool
    {
        for (Unit const* spirit : spirits)
        {
            float const d =
                std::hypot(slot.GetPositionX() - spirit->GetPositionX(), slot.GetPositionY() - spirit->GetPositionY());
            if (d < SPIRIT_NEAR_SLOT)
                return false;
        }
        return true;
    };

    // #260: the raid centroid decides, not a fixed slot order. Spirits spawn around the
    // Lich King, who stands where the main tank holds him, i.e. at the slot the raid already
    // uses. The old rule ("slot unsafe while a spirit is within 15y") threw the whole raid,
    // the main tank and the boss across the platform to the opposite slot on every wave,
    // straight through the spirits. Now the raid stays where it stands unless a Defile
    // makes that slot fatal.
    Position const raidCentre = ComputeGroupCentroid(bot);
    auto DistRaidTo = [&](Position const& p) -> float
    {
        return std::hypot(raidCentre.GetPositionX() - p.GetPositionX(), raidCentre.GetPositionY() - p.GetPositionY());
    };

    // Slot the raid already stands at (centroid within RAID_AT_SLOT_RADIUS), or -1.
    static constexpr float RAID_AT_SLOT_RADIUS = 18.0f;
    int raidSlot = -1;
    float raidSlotDist = RAID_AT_SLOT_RADIUS;
    for (int i = 0; i < 3; ++i)
    {
        float const d = DistRaidTo(slots[i]);
        if (d <= raidSlotDist)
        {
            raidSlotDist = d;
            raidSlot = i;
        }
    }

    // The straight way from the raid to a slot stays PATH_SPIRIT_MARGIN away from every spirit.
    static constexpr float PATH_SPIRIT_MARGIN = 9.0f;
    auto IsPathClearOfSpirits = [&](Position const& slot) -> bool
    {
        float const abx = slot.GetPositionX() - raidCentre.GetPositionX();
        float const aby = slot.GetPositionY() - raidCentre.GetPositionY();
        float const len2 = abx * abx + aby * aby;
        for (Unit const* spirit : spirits)
        {
            float const px = spirit->GetPositionX() - raidCentre.GetPositionX();
            float const py = spirit->GetPositionY() - raidCentre.GetPositionY();
            float const t = len2 > 0.01f ? std::clamp((px * abx + py * aby) / len2, 0.0f, 1.0f) : 0.0f;
            if (std::hypot(px - abx * t, py - aby * t) < PATH_SPIRIT_MARGIN)
                return false;
        }
        return true;
    };

    // Candidate order: the edge slot nearer to the raid, the other edge, the side slot last.
    int slotOrder[3] = {0, 2, 1};
    if (DistRaidTo(slots[2]) < DistRaidTo(slots[0]))
        std::swap(slotOrder[0], slotOrder[1]);

    auto PickNewSlot = [&]() -> int
    {
        if (raidSlot >= 0 && IsSlotSafeFromDefile(slots[raidSlot]))
            return raidSlot;
        for (int pri : slotOrder)
        {
            if (IsSlotSafeFromDefile(slots[pri]) && IsSlotSafeFromSpirits(slots[pri]) &&
                IsPathClearOfSpirits(slots[pri]))
                return pri;
        }
        for (int pri : slotOrder)
        {
            if (IsSlotSafeFromDefile(slots[pri]) && IsSlotSafeFromSpirits(slots[pri]))
                return pri;
        }
        return -1;
    };

    // Diagnostics for #260 (grep "[LK260]" in Playerbots.log): one line per slot decision, not per tick.
    auto LogSlotDecision = [&](char const* what, int slot, int atSlot)
    {
        if (slot < 0)
            return;
        LOG_INFO("playerbots",
                 "[LK260] {} instance={} slot={} raid_at_slot={} raid_centre=({:.0f},{:.0f}) spirits={} defiles={}",
                 what, bot->GetInstanceId(), slot, atSlot, raidCentre.GetPositionX(), raidCentre.GetPositionY(),
                 spiritCount, defiles.size());
    };

    if (sharedSlot >= 0 && sharedSlot < 3)
    {
        if (!IsSlotSafeFromDefile(slots[sharedSlot]))
        {
            // Defile is fatal: move regardless of spirits
            sharedSlot = -1;
        }
        else if (sharedSlot == 1 && IsSlotSafeFromSpirits(slots[1]))
        {
            // On the side slot: go back to an edge slot only if the way is clear
            for (int pri : slotOrder)
            {
                if (pri == 1)
                    continue;
                if (IsSlotSafeFromDefile(slots[pri]) && IsSlotSafeFromSpirits(slots[pri]) &&
                    IsPathClearOfSpirits(slots[pri]))
                {
                    sharedSlot = pri;
                    break;
                }
            }
        }
        // Spirits near the held slot are NOT a reason to leave it: they chase the raid wherever
        // it runs. Bots flee individually further below.
    }

    if (sharedSlot < 0)
    {
        sharedSlot = PickNewSlot();
        LogSlotDecision("pick", sharedSlot, raidSlot);

        if (sharedSlot < 0)
        {
            if (diff == RAID_DIFFICULTY_25MAN_HEROIC || diff == RAID_DIFFICULTY_10MAN_HEROIC)
            {
                // Heroic: Vile Spirits descend toward player positions — center is
                // NOT safer (spirits converge there too). Pick the slot with the
                // greatest clearance from the nearest Defile puddle instead.
                int bestSlot = 0;
                float bestClearance = -1.0f;
                for (int i = 0; i < 3; ++i)
                {
                    float minDist = std::numeric_limits<float>::max();
                    for (Unit const* defile : defiles)
                    {
                        float const d = std::hypot(slots[i].GetPositionX() - defile->GetPositionX(),
                                                   slots[i].GetPositionY() - defile->GetPositionY());
                        minDist = std::min(minDist, d);
                    }
                    if (minDist > bestClearance)
                    {
                        bestClearance = minDist;
                        bestSlot = i;
                    }
                }
                sharedSlot = bestSlot;
                // fall through to move logic below
            }
            else
            {
                // Normal mode: center gives max reaction time as spirits approach from edges.
                return MoveTo(bot->GetMapId(),
                              ICC_LICH_KING_CENTER_POSITION.GetPositionX(),
                              ICC_LICH_KING_CENTER_POSITION.GetPositionY(),
                              ICC_LICH_KING_CENTER_POSITION.GetPositionZ(),
                              false, false, false, true, MovementPriority::MOVEMENT_FORCED);
            }
        }
    }

    if (sharedSlot < 0 || sharedSlot >= 3)
        return false;

    int const chosen = sharedSlot;
    Position const& slotPos = slots[chosen];

    // Assist tank: stacks with the raid at the chosen vile slot, but allowed
    // a 40y leash to intercept the spirit nearest the slot. Keeps nitro boost
    // for chase speed.
    if (PlayerbotAI::IsAssistTank(bot))
    {
        if (!bot->HasAura(SPELL_NITRO_BOOSTS))
            bot->AddAura(SPELL_NITRO_BOOSTS, bot);
        if (!bot->HasAura(SPELL_PAIN_SUPPRESION))
            bot->AddAura(SPELL_PAIN_SUPPRESION, bot);
        if (!bot->HasAura(SPELL_AGEIS_OF_DALARAN))
            bot->AddAura(SPELL_AGEIS_OF_DALARAN, bot);

        static constexpr float LEASH_RADIUS = 40.0f;

        float const anchorX = slotPos.GetPositionX();
        float const anchorY = slotPos.GetPositionY();

        // Find spirit closest to the slot (not to bot) — that's the spirit
        // most likely to reach the raid stack first.
        Unit* chaseTarget = nullptr;
        float chaseTargetDist = std::numeric_limits<float>::max();
        for (Unit* spirit : spirits)
        {
            float const d = std::hypot(spirit->GetPositionX() - anchorX, spirit->GetPositionY() - anchorY);
            if (d < chaseTargetDist)
            {
                chaseTargetDist = d;
                chaseTarget = spirit;
            }
        }

        float ax = anchorX;
        float ay = anchorY;
        if (chaseTarget)
        {
            float tx = chaseTarget->GetPositionX();
            float ty = chaseTarget->GetPositionY();
            float const dxc = tx - anchorX;
            float const dyc = ty - anchorY;
            float const lenc = std::hypot(dxc, dyc);
            if (lenc > LEASH_RADIUS)
            {
                // Spirit too far from slot — clamp chase point to leash radius
                tx = anchorX + dxc * LEASH_RADIUS / lenc;
                ty = anchorY + dyc * LEASH_RADIUS / lenc;
            }
            ax = tx;
            ay = ty;
        }

        float az = slotPos.GetPositionZ();

        float const distToAnchor = std::hypot(bot->GetPositionX() - ax, bot->GetPositionY() - ay);
        if (distToAnchor <= ARRIVE_TOLERANCE)
            return false;

        auto const [sx, sy] = DefileAwareStep(ax, ay, defiles, diff);
        float sz = az;
        bot->UpdateAllowedPositionZ(sx, sy, sz);

        return MoveTo(bot->GetMapId(), sx, sy, sz, false, false, false, true, MovementPriority::MOVEMENT_FORCED, true,
                      false);
    }

    // Hunter trap duty: only the lowest-GUID alive bot hunter handles it so
    // multiple hunters don't pile up at center. Real-player hunters are skipped
    // — they may not know the strategy, so a bot owns the role.
    bool isDesignatedHunter = false;
    if (bot->getClass() == CLASS_HUNTER)
    {
        Group* hunterGroup = bot->GetGroup();
        if (hunterGroup)
        {
            ObjectGuid bestGuid;
            for (GroupReference* ref = hunterGroup->GetFirstMember(); ref; ref = ref->next())
            {
                Player* member = ref->GetSource();
                if (!member || !member->IsAlive())
                    continue;
                if (member->getClass() != CLASS_HUNTER)
                    continue;
                if (!GET_PLAYERBOT_AI(member))
                    continue;

                if (bestGuid.IsEmpty() || member->GetGUID() < bestGuid)
                    bestGuid = member->GetGUID();
            }
            isDesignatedHunter = (!bestGuid.IsEmpty() && bot->GetGUID() == bestGuid);
        }
    }

    // Skip the spirit-flee logic entirely if boss is casting Harvest Soul(s).
    // The harvested player must stay alive — flee movement breaks range for
    // healers and gets the soul victim killed, buffing LK and wiping raid.
    Unit* Boss = AI_VALUE2(Unit*, "find target", "the lich king");
    bool const bossCastingHarvest = Boss && Boss->HasUnitState(UNIT_STATE_CASTING) &&
        (Boss->FindCurrentSpellBySpellId(SPELL_HARVEST_SOUL_LK) ||
         Boss->FindCurrentSpellBySpellId(SPELL_HARVEST_SOULS_LK_25) ||
         Boss->FindCurrentSpellBySpellId(SPELL_HARVEST_SOULS_LK_H1) ||
         Boss->FindCurrentSpellBySpellId(SPELL_HARVEST_SOULS_LK_H2) ||
         Boss->FindCurrentSpellBySpellId(SPELL_HARVEST_SOULS_LK_H3));

    if (!PlayerbotAI::IsTank(bot) && !bossCastingHarvest)
    {
        // Flee to MT if a spirit is targeting this bot OR is within FLEE_RANGE.
        // Either condition is enough — proximity catches spirits that haven't
        // committed a target yet, targeting catches faraway chasers.
        static constexpr float FLEE_RANGE = 15.0f;

        Unit* chaser = nullptr;
        for (Unit* spirit : spirits)
        {
            bool const isTargetingBot = spirit->GetVictim() &&
                                        spirit->GetVictim()->GetGUID() == bot->GetGUID();
            bool const isClose = bot->GetDistance2d(spirit) < FLEE_RANGE;
            if (isTargetingBot || isClose)
            {
                chaser = spirit;
                break;
            }
        }

        // #323: a spirit that has picked THIS bot as its victim bursts on contact (Spirit Burst, 5 yards,
        // 18849 damage to everyone in reach). Running to the main tank dragged it into the raid stack, so the
        // raid "stood at the boss" and took the burst together. The victim now kites it away from the stack
        // to its own point and takes the burst alone.
        bool victimOfSpirit = false;
        for (Unit* spirit : spirits)
        {
            if (spirit->GetVictim() && spirit->GetVictim()->GetGUID() == bot->GetGUID())
            {
                victimOfSpirit = true;
                break;
            }
        }

        if (victimOfSpirit)
        {
            static constexpr float KITE_DISTANCE = 18.0f;
            static constexpr float KITE_ARRIVE = 3.0f;
            static constexpr int KITE_SPREAD_SLOTS = 7;
            static constexpr float KITE_SPREAD_RAD = 20.0f * static_cast<float>(M_PI) / 180.0f;

            // The point depends only on the chosen slot and the bot, so it stays put while the raid moves.
            // From the slot towards the platform centre (the slots sit at the edge), turned by a per-bot
            // angle so that several victims do not burst on one spot.
            float toCentreX = ICC_LICH_KING_CENTER_POSITION.GetPositionX() - slotPos.GetPositionX();
            float toCentreY = ICC_LICH_KING_CENTER_POSITION.GetPositionY() - slotPos.GetPositionY();
            if (std::hypot(toCentreX, toCentreY) < 1.0f)
            {
                toCentreX = 1.0f;
                toCentreY = 0.0f;
            }
            int const spreadIdx = static_cast<int>(bot->GetGUID().GetCounter() % KITE_SPREAD_SLOTS) -
                                  KITE_SPREAD_SLOTS / 2;
            float const angle = std::atan2(toCentreY, toCentreX) + static_cast<float>(spreadIdx) * KITE_SPREAD_RAD;
            float const kiteX = slotPos.GetPositionX() + std::cos(angle) * KITE_DISTANCE;
            float const kiteY = slotPos.GetPositionY() + std::sin(angle) * KITE_DISTANCE;

            float const distToKite = std::hypot(bot->GetPositionX() - kiteX, bot->GetPositionY() - kiteY);

            if (IsLkKiteLogDue(bot->GetGUID()))
                LOG_INFO("playerbots", "[LK323] kite instance={} bot={} slot={} dist_to_kite={:.0f} spirits={}",
                         bot->GetInstanceId(), bot->GetName(), chosen, distToKite, spiritCount);

            if (distToKite <= KITE_ARRIVE)
                return false;

            auto const [kx, ky] = DefileAwareStep(kiteX, kiteY, defiles, diff);
            float kz = slotPos.GetPositionZ();
            bot->UpdateAllowedPositionZ(kx, ky, kz);
            return MoveTo(bot->GetMapId(), kx, ky, kz, false, false, false, true, MovementPriority::MOVEMENT_FORCED,
                          true, false);
        }

        if (chaser)
        {
            // Flee toward main tank in 10y increments, leash ignored
            Unit* mainTank = AI_VALUE(Unit*, "main tank");
            if (mainTank && mainTank->IsAlive())
            {
                auto const [fx, fy] = DefileAwareStep(mainTank->GetPositionX(), mainTank->GetPositionY(), defiles, diff);
                float fz = slotPos.GetPositionZ();
                bot->UpdateAllowedPositionZ(fx, fy, fz);
                return MoveTo(bot->GetMapId(), fx, fy, fz, false, false, false, true, MovementPriority::MOVEMENT_FORCED,
                              true, false);
            }
            // No MT — fall through to leash logic
        }
    }

    // Designated hunter: anchored at platform center with 30y leash. Drops
    // Frost Trap to slow spirits. If a spirit is targeting the hunter, flee
    // toward main tank in 10y steps (leash ignored, trap not dropped).
    if (isDesignatedHunter)
    {
        static constexpr float HUNTER_CENTER_X = 503.62f;
        static constexpr float HUNTER_CENTER_Y = -2124.73f;
        static constexpr float HUNTER_LEASH = 4.0f;
        static constexpr float HUNTER_DROP_TOLERANCE = 5.0f;

        float const dxh = bot->GetPositionX() - HUNTER_CENTER_X;
        float const dyh = bot->GetPositionY() - HUNTER_CENTER_Y;
        float const distToCenter = std::hypot(dxh, dyh);

        if (distToCenter > HUNTER_LEASH)
        {
            if (IsLkKiteLogDue(bot->GetGUID()))
                LOG_INFO("playerbots", "[LK343] hunter walk instance={} bot={} dist_to_center={:.0f} spirits={}",
                         bot->GetInstanceId(), bot->GetName(), distToCenter, spiritCount);
            auto const [hx, hy] = DefileAwareStep(HUNTER_CENTER_X, HUNTER_CENTER_Y, defiles, diff);
            float hz = slotPos.GetPositionZ();
            bot->UpdateAllowedPositionZ(hx, hy, hz);
            return MoveTo(bot->GetMapId(), hx, hy, hz, false, false, false, true,
                          MovementPriority::MOVEMENT_FORCED, true, false);
        }

        if (distToCenter <= HUNTER_DROP_TOLERANCE && !bot->GetSpellHistory()->HasCooldown(SPELL_FROST_TRAP1))
        {
            bool const trapped = botAI->CastSpell("frost trap", bot);
            if (trapped || IsLkKiteLogDue(bot->GetGUID()))
                LOG_INFO("playerbots", "[LK343] trap instance={} bot={} cast={} dist_to_center={:.0f} spirits={}",
                         bot->GetInstanceId(), bot->GetName(), trapped, distToCenter, spiritCount);
            if (trapped)
                return true;
        }
        else if (IsLkKiteLogDue(bot->GetGUID()))
            LOG_INFO("playerbots", "[LK343] notrap instance={} bot={} dist_to_center={:.0f} cooldown={} spirits={}",
                     bot->GetInstanceId(), bot->GetName(), distToCenter,
                     bot->GetSpellHistory()->HasCooldown(SPELL_FROST_TRAP1), spiritCount);

        return false;
    }

    // Healers may stay up to 20y from the slot so they can heal the assist tank
    float const arriveTol = PlayerbotAI::IsHeal(bot) ? 20.0f : ARRIVE_TOLERANCE;

    float const tx = slotPos.GetPositionX();
    float const ty = slotPos.GetPositionY();
    float const distToSlot = std::hypot(bot->GetPositionX() - tx, bot->GetPositionY() - ty);
    if (distToSlot <= arriveTol)
        return false;

    auto const [sx, sy] = DefileAwareStep(tx, ty, defiles, diff);
    float sz = slotPos.GetPositionZ();
    bot->UpdateAllowedPositionZ(sx, sy, sz);

    return MoveTo(bot->GetMapId(), sx, sy, sz, false, false, false, true,
                  MovementPriority::MOVEMENT_FORCED, true, false);
}

bool IccLichKingAddsAction::HandleIceSphereMechanics()
{
    if (!PlayerbotAI::IsRangedDps(bot))
        return false;

    Group* group = bot->GetGroup();
    if (!group)
        return false;

    static constexpr uint8 SPHERE_ICON = RtiTargetValue::circleIndex;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    Unit* currentMark = botAI->GetUnit(group->GetTargetIcon(SPHERE_ICON));
    bool const sphereMarked = currentMark && currentMark->IsAlive() &&
                              IsIceSphere(currentMark->GetEntry());

    if (!sphereMarked)
    {
        Unit* nearestSphere = nullptr;
        float nearestDist = std::numeric_limits<float>::max();

        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || !IsIceSphere(unit->GetEntry()))
                continue;

            float const dist = bot->GetDistance(unit);
            if (dist < nearestDist)
            {
                nearestDist = dist;
                nearestSphere = unit;
            }
        }

        if (nearestSphere)
            group->SetTargetIcon(SPHERE_ICON, bot->GetGUID(), nearestSphere->GetGUID());
        else
        {
            if (!group->GetTargetIcon(SPHERE_ICON).IsEmpty())
                group->SetTargetIcon(SPHERE_ICON, bot->GetGUID(), ObjectGuid::Empty);
            return false;
        }

        currentMark = botAI->GetUnit(group->GetTargetIcon(SPHERE_ICON));
    }

    if (currentMark && currentMark->IsAlive())
    {
        bot->SetTarget(currentMark->GetGUID());
        bot->SetFacingToObject(currentMark);
        Attack(currentMark);
        return true;
    }

    return false;
}

bool IccLichKingAddsAction::IsValkyr(Unit* unit)
{
    return IsLkValkyr(unit);
}

bool IccLichKingAddsAction::ApplyCCToValkyr(Unit* valkyr)
{
    switch (bot->getClass())
    {
        case CLASS_MAGE:
            if (!botAI->HasAura("Deep Freeze", valkyr) && botAI->CanCastSpell("Deep Freeze", valkyr))
                return botAI->CastSpell("Deep Freeze", valkyr);
            if (!botAI->HasAura("Frost Nova", valkyr) && botAI->CanCastSpell("Frost Nova", valkyr))
                return botAI->CastSpell("Frost Nova", valkyr);
            if (!botAI->HasAura("Cone of Cold", valkyr) && botAI->CanCastSpell("Cone of Cold", valkyr))
                return botAI->CastSpell("Cone of Cold", valkyr);
            if (!botAI->HasAura("Frostbolt", valkyr) && botAI->CanCastSpell("Frostbolt", valkyr))
                return botAI->CastSpell("Frostbolt", valkyr);
            if (!botAI->HasAura("Slow", valkyr) && botAI->CanCastSpell("Slow", valkyr))
                return botAI->CastSpell("Slow", valkyr);
            break;
        case CLASS_DRUID:
            if (!botAI->HasAura("Bash", valkyr) && botAI->CanCastSpell("Bash", valkyr))
                return botAI->CastSpell("Bash", valkyr);
            if (!botAI->HasAura("Maim", valkyr) && botAI->CanCastSpell("Maim", valkyr))
                return botAI->CastSpell("Maim", valkyr);
            break;
        case CLASS_PALADIN:
            if (!botAI->HasAura("Hammer of Justice", valkyr) && botAI->CanCastSpell("Hammer of Justice", valkyr))
                return botAI->CastSpell("Hammer of Justice", valkyr);
            break;
        case CLASS_WARRIOR:
            if (!botAI->HasAura("Concussion Blow", valkyr) && botAI->CanCastSpell("Concussion Blow", valkyr))
                return botAI->CastSpell("Concussion Blow", valkyr);
            if (!botAI->HasAura("Shockwave", valkyr) && botAI->CanCastSpell("Shockwave", valkyr))
                return botAI->CastSpell("Shockwave", valkyr);
            if (!botAI->HasAura("Intercept", valkyr) && botAI->CanCastSpell("Intercept", valkyr))
                return botAI->CastSpell("Intercept", valkyr);
            if (!botAI->HasAura("Charge", valkyr) && botAI->CanCastSpell("Charge", valkyr))
                return botAI->CastSpell("Charge", valkyr);
            if (!botAI->HasAura("Hamstring", valkyr) && botAI->CanCastSpell("Hamstring", valkyr))
                return botAI->CastSpell("Hamstring", valkyr);
            if (!botAI->HasAura("Piercing Howl", valkyr) && botAI->CanCastSpell("Piercing Howl", valkyr))
                return botAI->CastSpell("Piercing Howl", valkyr);
            break;
        case CLASS_HUNTER:
            if (!botAI->HasAura("Intimidation", valkyr) && botAI->CanCastSpell("Intimidation", valkyr))
                return botAI->CastSpell("Intimidation", valkyr);
            if (!botAI->HasAura("Concussive Shot", valkyr) && botAI->CanCastSpell("Concussive Shot", valkyr))
                return botAI->CastSpell("Concussive Shot", valkyr);
            if (!botAI->HasAura("Wing Clip", valkyr) && botAI->CanCastSpell("Wing Clip", valkyr))
                return botAI->CastSpell("Wing Clip", valkyr);
            if (!botAI->HasAura("Freezing Trap", valkyr) && botAI->CanCastSpell("Freezing Trap", valkyr))
                return botAI->CastSpell("Freezing Trap", valkyr);
            break;
        case CLASS_ROGUE:
            if (!botAI->HasAura("Kidney Shot", valkyr) && botAI->CanCastSpell("Kidney Shot", valkyr))
                return botAI->CastSpell("Kidney Shot", valkyr);
            if (!botAI->HasAura("Gouge", valkyr) && botAI->CanCastSpell("Gouge", valkyr))
                return botAI->CastSpell("Gouge", valkyr);
            if (!botAI->HasAura("Blind", valkyr) && botAI->CanCastSpell("Blind", valkyr))
                return botAI->CastSpell("Blind", valkyr);
            if (!botAI->HasAura("Deadly Throw", valkyr) && botAI->CanCastSpell("Deadly Throw", valkyr))
                return botAI->CastSpell("Deadly Throw", valkyr);
            break;
        case CLASS_SHAMAN:
            if (!botAI->HasAura("Thunderstorm", valkyr) && botAI->CanCastSpell("Thunderstorm", valkyr))
                return botAI->CastSpell("Thunderstorm", valkyr);
            if (!botAI->HasAura("Frost Shock", valkyr) && botAI->CanCastSpell("Frost Shock", valkyr))
                return botAI->CastSpell("Frost Shock", valkyr);
            if (!botAI->HasAura("Earthbind Totem", valkyr) && botAI->CanCastSpell("Earthbind Totem", valkyr))
                return botAI->CastSpell("Earthbind Totem", valkyr);
            break;
        case CLASS_DEATH_KNIGHT:
            if (!botAI->HasAura("Hungering Cold", valkyr) && botAI->CanCastSpell("Hungering Cold", valkyr))
                return botAI->CastSpell("Hungering Cold", valkyr);
            if (!botAI->HasAura("Gnaw", valkyr) && botAI->CanCastSpell("Gnaw", valkyr))
                return botAI->CastSpell("Gnaw", valkyr);
            if (!botAI->HasAura("Chains of Ice", valkyr) && botAI->CanCastSpell("Chains of Ice", valkyr))
                return botAI->CastSpell("Chains of Ice", valkyr);
            if (!botAI->HasAura("Desecration", valkyr) && botAI->CanCastSpell("Desecration", valkyr))
                return botAI->CastSpell("Desecration", valkyr);
            break;
        case CLASS_PRIEST:
            if (!botAI->HasAura("Psychic Horror", valkyr) && botAI->CanCastSpell("Psychic Horror", valkyr))
                return botAI->CastSpell("Psychic Horror", valkyr);
            if (!botAI->HasAura("Mind Flay", valkyr) && botAI->CanCastSpell("Mind Flay", valkyr))
                return botAI->CastSpell("Mind Flay", valkyr);
            break;
        case CLASS_WARLOCK:
            if (!botAI->HasAura("Shadowfury", valkyr) && botAI->CanCastSpell("Shadowfury", valkyr))
                return botAI->CastSpell("Shadowfury", valkyr);
            if (!botAI->HasAura("Death Coil", valkyr) && botAI->CanCastSpell("Death Coil", valkyr))
                return botAI->CastSpell("Death Coil", valkyr);
            if (!botAI->HasAura("Curse of Exhaustion", valkyr) && botAI->CanCastSpell("Curse of Exhaustion", valkyr))
                return botAI->CastSpell("Curse of Exhaustion", valkyr);
            break;
        default:
            break;
    }

    return false;
}
