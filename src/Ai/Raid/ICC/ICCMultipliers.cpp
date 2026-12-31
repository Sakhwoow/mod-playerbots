/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ICCMultipliers.h"
#include "AttackAction.h"
#include "ChooseTargetActions.h"
#include "DKActions.h"
#include "DruidActions.h"
#include "DruidBearActions.h"
#include "DruidShapeshiftActions.h"
#include "FollowActions.h"
#include "GenericSpellActions.h"
#include "HunterActions.h"
#include "ICCActions.h"
#include "ICCScripts.h"
#include "ICCTriggers.h"
#include "InstanceScript.h"
#include "MageActions.h"
#include "MovementActions.h"
#include "PaladinActions.h"
#include "PetsAction.h"
#include "PlayerbotAI.h"
#include "PriestActions.h"
#include "ReachTargetActions.h"
#include "RogueActions.h"
#include "ShamanActions.h"
#include "UseMeetingStoneAction.h"
#include "WarlockActions.h"
#include "WarriorActions.h"

#include <mutex>
#include <unordered_map>

// LM
float IccLmMultiplier::GetValue(Action* action)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "lord marrowgar");
    if (!boss || !boss->IsInCombat())
    {
        _combatStartMs = 0;
        return 1.0f;
    }

    if (_combatStartMs == 0)
        _combatStartMs = getMSTime();

    uint32 const elapsed = getMSTime() - _combatStartMs;

    // Block Heroism/Bloodlust for the first 15 seconds so tank can establish aggro
    if (elapsed < 15000)
    {
        if (dynamic_cast<CastHeroismAction*>(action) || dynamic_cast<CastBloodlustAction*>(action))
            return 0.0f;
    }

    // Non-tanks wait 5 seconds before attacking to avoid pulling aggro off the tank
    if (elapsed < 5000 && !botAI->IsTank(bot))
    {
        if (dynamic_cast<AttackAction*>(action) || dynamic_cast<AttackRtiTargetAction*>(action))
            return 0.0f;
    }

    // Sustained DPS reduction for non-tanks to help tanks hold aggro throughout the fight
    if (!botAI->IsTank(bot))
    {
        if (dynamic_cast<AttackAction*>(action) || dynamic_cast<AttackRtiTargetAction*>(action))
            return 0.7f;
    }

    return 1.0f;
}

// Lady Deathwhisper
float IccLadyDeathwhisperMultiplier::GetValue(Action* action)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "lady deathwhisper");
    if (!boss)
        return 1.0f;

    if (dynamic_cast<FleeAction*>(action) || dynamic_cast<CastBlinkBackAction*>(action) || dynamic_cast<FollowAction*>(action) || dynamic_cast<CombatFormationMoveAction*>(action))
        return 0.0f;

    static constexpr uint32 VENGEFUL_SHADE_ID = NPC_SHADE;

    // Get the nearest hostile NPCs
    const GuidVector npcs = AI_VALUE(GuidVector, "nearest hostile npcs");

    // Allow the IccShadeLadyDeathwhisperAction to run
    if (dynamic_cast<IccShadeLadyDeathwhisperAction*>(action))
        return 1.0f;

    for (auto const& npcGuid : npcs)
    {
        Unit* shade = botAI->GetUnit(npcGuid);

        if (!shade || shade->GetEntry() != VENGEFUL_SHADE_ID)
            continue;

        if (!shade->GetVictim() || shade->GetVictim()->GetGUID() != bot->GetGUID())
            continue;

        return 0.0f; // Cancel all other actions when we need to handle Vengeful Shade
    }

    return 1.0f;
}

// dbs
float IccAddsDbsMultiplier::GetValue(Action* action)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "deathbringer saurfang");
    if (!boss)
        return 1.0f;

    if (dynamic_cast<DpsAoeAction*>(action) || dynamic_cast<CastHurricaneAction*>(action) ||
        dynamic_cast<CastVolleyAction*>(action) || dynamic_cast<CastBlizzardAction*>(action) ||
        dynamic_cast<CastStarfallAction*>(action) || dynamic_cast<FanOfKnivesAction*>(action) ||
        dynamic_cast<CastWhirlwindAction*>(action) || dynamic_cast<CastMindSearAction*>(action) ||
        dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<FollowAction*>(action) ||
        dynamic_cast<FleeAction*>(action) || dynamic_cast<CastArmyOfTheDeadAction*>(action))
        return 0.0f;

    if (PlayerbotAI::IsRanged(bot))
        if (dynamic_cast<ReachSpellAction*>(action))
            return 0.0f;

    if (PlayerbotAI::IsTank(bot))
    {
        Aura* aura = botAI->GetAura("rune of blood", bot);
        if (aura)
        {
            if (dynamic_cast<CastTauntAction*>(action) ||
                dynamic_cast<CastDarkCommandAction*>(action) ||
                dynamic_cast<CastHandOfReckoningAction*>(action) ||
                dynamic_cast<CastGrowlAction*>(action))
                return 0.0f;

            if (dynamic_cast<MovementAction*>(action))
                return 1.0f;

            return 0.0f;
        }
    }

    return 1.0f;
}

// Gunship
float IccGunshipMultiplier::GetValue(Action* action)
{
    // Detect gunship encounter via instance state — avoids 2×200m grid scans every tick
    Map* gunshipMap = bot->GetMap();
    if (!gunshipMap || !gunshipMap->IsDungeon())
        return 1.0f;
    InstanceScript* gunshipInst = ((InstanceMap*)gunshipMap)->GetInstanceScript();
    if (!gunshipInst || gunshipInst->GetBossState(2 /* DATA_ICECROWN_GUNSHIP_BATTLE */) != IN_PROGRESS)
        return 1.0f;

    Unit* saurfang = bot->FindNearestCreature(NPC_HIGH_OVERLORD_SAURFANG, 60.0f);
    Unit* muradin = bot->FindNearestCreature(NPC_MURADIN_BRONZEBEARD, 60.0f);
    bool const inGunship = (saurfang && saurfang->IsAlive() && saurfang->IsHostileTo(bot)) ||
                           (muradin && muradin->IsAlive() && muradin->IsHostileTo(bot));
    if (!inGunship)
        return 1.0f;

    if (dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<FollowAction*>(action))
        return 0.0f;

    // Main tank is locked to captain via IccGunshipRocketJumpAction — block RTI targeting
    if (PlayerbotAI::IsMainTank(bot) && dynamic_cast<AttackRtiTargetAction*>(action))
        return 0.0f;

    // Bot in transit between ships: lock to rocket-jump action only so combat/movement
    // actions don't interfere with jump packet timing.
    bool const isHordeSide = muradin && muradin->IsAlive() && muradin->IsHostileTo(bot);
    //@TODO use isAllySide or remove.
    //bool const isAllySide = saurfang && saurfang->IsAlive() && saurfang->IsHostileTo(bot);
    Position const friendlyPoint = isHordeSide ? ICC_GUNSHIP_ROCKET_JUMP_HORDE_FRIENDLY_POINT
                                               : ICC_GUNSHIP_ROCKET_JUMP_ALLY_FRIENDLY_POINT;
    Position const middlePoint = isHordeSide ? ICC_GUNSHIP_ROCKET_JUMP_HORDE_MIDDLE_POINT
                                             : ICC_GUNSHIP_ROCKET_JUMP_ALLY_MIDDLE_POINT;
    Position const attackPos = isHordeSide ? ICC_GUNSHIP_ROCKET_JUMP_HORDE
                                           : ICC_GUNSHIP_ROCKET_JUMP_ALLY;
    static constexpr float JUMP_GATE = 30.0f;
    bool const nearFriendly = bot->GetExactDist2d(friendlyPoint) <= JUMP_GATE;
    bool const nearMiddle = bot->GetExactDist2d(middlePoint) <= JUMP_GATE;
    bool const nearAttack = bot->GetExactDist2d(attackPos) <= JUMP_GATE;
    if (!nearFriendly && !nearMiddle && !nearAttack)
    {
        if (!dynamic_cast<IccGunshipRocketJumpAction*>(action))
            return 0.0f;
    }

    return 1.0f;
}

// Dogs
float IccDogsMultiplier::GetValue(Action* action)
{
    if (!AI_VALUE2(Unit*, "find target", "stinky") && !AI_VALUE2(Unit*, "find target", "precious"))
        return 1.0f;

    if (PlayerbotAI::IsTank(bot))
    {
        Aura* aura = botAI->GetAura("mortal wound", bot, false, true);
        if (aura && aura->GetStackAmount() >= 8)
        {
            if (dynamic_cast<MovementAction*>(action))
                return 1.0f;

            if (dynamic_cast<CastTauntAction*>(action) ||
                dynamic_cast<CastDarkCommandAction*>(action) ||
                dynamic_cast<CastHandOfReckoningAction*>(action) ||
                dynamic_cast<CastGrowlAction*>(action))
                return 0.0f;

            return 0.0f;
        }
    }

    if (dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<FollowAction*>(action))
        return 0.0f;

    return 1.0f;
}

// Festergut
float IccFestergutMultiplier::GetValue(Action* action)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "festergut");
    if (!boss)
        return 1.0f;

    if (dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<FollowAction*>(action))
        return 0.0f;

    if (dynamic_cast<FleeAction*>(action))
        return 0.0f;

    if (dynamic_cast<CastDisengageAction*>(action) || dynamic_cast<CastBlinkBackAction*>(action))
        return 0.0f;

    if (PlayerbotAI::IsTank(bot))
    {
        Aura* aura = botAI->GetAura("gastric bloat", bot, false, true);
        if (aura && aura->GetStackAmount() >= 6)
        {
            if (dynamic_cast<CastTauntAction*>(action) ||
                dynamic_cast<CastDarkCommandAction*>(action) ||
                dynamic_cast<CastHandOfReckoningAction*>(action) ||
                dynamic_cast<CastGrowlAction*>(action))
                return 0.0f;

            if (dynamic_cast<MovementAction*>(action))
                return 1.0f;

            return 0.0f;
        }
    }

    if (dynamic_cast<IccFestergutSporeAction*>(action))
        return 1.0f;

    if (bot->HasAura(SPELL_GAS_SPORE))
    {
        if (dynamic_cast<MovementAction*>(action) || dynamic_cast<FleeAction*>(action) ||
            dynamic_cast<ReachSpellAction*>(action))
            return 0.0f;
    }

    // Hold position during the 8s malleable goo wait window so the bot can
    // keep DPS/heal rotations running without drifting back into the impact.
    // Avoid action itself is whitelisted (may still need to dodge new goos).
    {
        auto const& waitMap = IcecrownHelpers::IccState(bot->GetMap()->GetInstanceId()).festergutGooWaitUntil;
        auto it = waitMap.find(bot->GetGUID());
        if (it != waitMap.end() && getMSTime() < it->second)
        {
            if (dynamic_cast<IccFestergutAvoidMalleableGooAction*>(action))
                return 1.0f;

            if (dynamic_cast<MovementAction*>(action))
                return 0.0f;
        }
    }

    return 1.0f;
}

// Rotface
float IccRotfaceMultiplier::GetValue(Action* action)
{
    Unit* boss1 = AI_VALUE2(Unit*, "find target", "rotface");
    if (!boss1)
        return 1.0f;

    {
        uint32 const now = getMSTime();
        IcecrownHelpers::IccInstanceState& st = IcecrownHelpers::IccState(bot->GetMap()->GetInstanceId());
        auto const& waitMap = st.rotfaceVileGasWaitUntil;
        auto it = waitMap.find(bot->GetGUID());
        bool const inWait = it != waitMap.end() && now < it->second;
        bool const isVictim =
            st.rotfaceVileGas.victimGuid == bot->GetGUID() &&
            getMSTimeDiff(st.rotfaceVileGas.castTime, now) < 8000;

        if (isVictim || inWait || botAI->HasAura("Vile Gas", bot))
        {
            if (dynamic_cast<IccRotfaceAvoidVileGasAction*>(action))
                return 1.0f;
            if (dynamic_cast<MovementAction*>(action))
                return 0.0f;
        }
    }

    if (botAI->HasAura("Vile Gas", bot))
        return 0.0f;

    if (PlayerbotAI::IsTank(bot) && dynamic_cast<TankAssistAction*>(action))
        return 0.0f;

    if (dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<AvoidAoeAction*>(action))
        return 0.0f;

    if (dynamic_cast<FleeAction*>(action) && !(bot->getClass() == CLASS_HUNTER))
        return 0.0f;

    if (dynamic_cast<CastBlinkBackAction*>(action) || dynamic_cast<CastArmyOfTheDeadAction*>(action))
        return 0.0f;

    if (PlayerbotAI::IsAssistTank(bot) &&
        (dynamic_cast<AttackRtiTargetAction*>(action) || dynamic_cast<TankAssistAction*>(action) ||
         dynamic_cast<CastTauntAction*>(action) || dynamic_cast<CastDarkCommandAction*>(action) ||
         dynamic_cast<CastHandOfReckoningAction*>(action) || dynamic_cast<CastGrowlAction*>(action)))
        return 0.0f;

    if (PlayerbotAI::IsAssistTank(bot) && boss1 && bot->GetVictim() == boss1)
    {
        bot->AttackStop();
        bot->SetTarget(ObjectGuid::Empty);
        return 0.0f;
    }

    // Never cure/dispel Mutated Infection — it must expire naturally to spawn a small ooze
    if (dynamic_cast<CurePartyMemberAction*>(action) || dynamic_cast<CastCleanseDiseaseAction*>(action) ||
        dynamic_cast<CastCleanseDiseaseOnPartyAction*>(action) ||
        dynamic_cast<CastCleanseSpiritCurseOnPartyAction*>(action) || dynamic_cast<CastCleanseSpiritAction*>(action))
        return 0.0f;

    {
        Creature* bigOoze = bot->FindNearestCreature(NPC_BIG_OOZE, 60.0f);
        bool castingNow = bigOoze && bigOoze->IsAlive() &&
            bigOoze->HasUnitState(UNIT_STATE_CASTING) && bigOoze->FindCurrentSpellBySpellId(SPELL_UNSTABLE_OOZE_EXPLOSION);

        if (castingNow && (dynamic_cast<MovementAction*>(action) || dynamic_cast<IccRotfaceGroupPositionAction*>(action)) &&
            !dynamic_cast<IccRotfaceMoveAwayFromExplosionAction*>(action))
            return 0.0f;
    }

    return 1.0f;
}

// pp
float IccAddsPutricideMultiplier::GetValue(Action* action)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "professor putricide");
    if (!boss)
        return 1.0f;
    Unit* boss1 = AI_VALUE2(Unit*, "find target", "rotface");
    if (boss1)
        return 1.0f;
    Unit* boss2 = AI_VALUE2(Unit*, "find target", "festergut");
    if (boss2)
        return 1.0f;

    if (Unit* vehBase = bot->GetVehicleBase())
    {
        uint32 e = vehBase->GetEntry();
        if (e == NPC_MUTATED_ABOMINATION_10 || e == NPC_MUTATED_ABOMINATION_25)
        {
            if (dynamic_cast<IccPutricideAbominationAction*>(action))
                return 1.0f;
            return 0.0f;
        }
    }

    bool hasGaseousBloat = botAI->HasAura("Gaseous Bloat", bot);
    bool hasUnboundPlague = botAI->HasAura("Unbound Plague", bot);

    if (PlayerbotAI::IsTank(bot) &&
        bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
    {
        if (dynamic_cast<FollowAction*>(action) ||
            dynamic_cast<IccPutricideAvoidMalleableGooAction*>(action))
            return 1.0f;
        return 0.0f;
    }

    if (!(bot->getClass() == CLASS_HUNTER) && dynamic_cast<FleeAction*>(action))
        return 0.0f;

    if (dynamic_cast<CombatFormationMoveAction*>(action))
        return 0.0f;

    if (dynamic_cast<CastDisengageAction*>(action))
        return 0.0f;

    if (dynamic_cast<CastBlinkBackAction*>(action))
        return 0.0f;

    if (PlayerbotAI::IsTank(bot))
    {
        auto GetPlagueStacks = [&](Unit* unit) -> uint32
        {
            if (!unit)
                return 0;
            Aura* a = botAI->GetAura("mutated plague", unit, false, true);
            return a ? a->GetStackAmount() : 0;
        };

        uint32 const myStacks = GetPlagueStacks(bot);

        // Another tank has fewer stacks — they should be tanking instead of us.
        // Block generic taunts (so we don't fight for aggro), keep movement, and
        // cancel the rest of the rotation (IccPutricideMutatedPlagueAction owns
        // the AttackStop/taunt handoff).
        bool anotherTankHasFewer = false;
        if (Group* group = bot->GetGroup())
        {
            for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
            {
                Player* member = itr->GetSource();
                if (!member || member == bot || !member->IsAlive() || !member->IsInWorld())
                    continue;
                if (!PlayerbotAI::IsTank(member))
                    continue;
                if (member->GetVehicleBase())
                    continue;

                if (GetPlagueStacks(member) < myStacks)
                {
                    anotherTankHasFewer = true;
                    break;
                }
            }
        }

        if (anotherTankHasFewer)
        {
            if (dynamic_cast<CastTauntAction*>(action) ||
                dynamic_cast<CastDarkCommandAction*>(action) ||
                dynamic_cast<CastHandOfReckoningAction*>(action) ||
                dynamic_cast<CastGrowlAction*>(action))
                return 0.0f;

            if (dynamic_cast<MovementAction*>(action))
                return 1.0f;

            if (dynamic_cast<IccPutricideMutatedPlagueAction*>(action))
                return 1.0f;

            return 0.0f;
        }
    }

    if (hasGaseousBloat)
    {
        if (dynamic_cast<IccPutricideGasCloudAction*>(action))
            return 1.0f;

        if (dynamic_cast<IccPutricideGrowingOozePuddleAction*>(action))
            return 1.0f;

        if (PlayerbotAI::IsHeal(bot))
            return 1.0f;
        else
            return 0.0f; // Cancel all other actions when we need to handle Gaseous Bloat
    }

    if (hasUnboundPlague && boss && !boss->HealthBelowPct(35))
    {
        if (dynamic_cast<IccPutricideAvoidMalleableGooAction*>(action))
            return 1.0f;
        else
            return 0.0f; // Cancel all other actions when we need to handle Unbound Plague
    }

    if (dynamic_cast<IccPutricideVolatileOozeAction*>(action))
    {
        if (dynamic_cast<IccPutricideAvoidMalleableGooAction*>(action))
            return 1.0f;
        if (dynamic_cast<IccPutricideGrowingOozePuddleAction*>(action) && !PlayerbotAI::IsMainTank(bot))
            return 0.0f;
    }

    return 1.0f;
}

// bpc
// Area-of-effect actions the bots must not use during the Blood Prince Council: they hit the other princes, the
// Kinetic Bombs and the Dark Nuclei. #402 (item 6): the Bladestorm, Cleave, Blade Flurry, Divine Storm, Multi-Shot,
// Chain Lightning, Howling Blast, Blood Boil, Pestilence, Seed of Corruption, Hellfire and Typhoon were missing.
static bool IccBpcIsBannedAoeAction(Action* action)
{
    return dynamic_cast<DpsAoeAction*>(action) || dynamic_cast<CastHurricaneAction*>(action) ||
           dynamic_cast<CastVolleyAction*>(action) || dynamic_cast<CastBlizzardAction*>(action) ||
           dynamic_cast<CastStarfallAction*>(action) || dynamic_cast<FanOfKnivesAction*>(action) ||
           dynamic_cast<CastWhirlwindAction*>(action) || dynamic_cast<CastMindSearAction*>(action) ||
           dynamic_cast<CastMagmaTotemAction*>(action) || dynamic_cast<CastFlamestrikeAction*>(action) ||
           dynamic_cast<CastExplosiveTrapAction*>(action) || dynamic_cast<CastExplosiveShotBaseAction*>(action) ||
           dynamic_cast<CastArmyOfTheDeadAction*>(action) || dynamic_cast<CastDeathAndDecayAction*>(action) ||
           dynamic_cast<CastConsecrationAction*>(action) || dynamic_cast<CastThunderClapAction*>(action) ||
           dynamic_cast<CastShockwaveAction*>(action) || dynamic_cast<CastSweepingStrikesAction*>(action) ||
           dynamic_cast<CastBladestormAction*>(action) || dynamic_cast<CastCleaveAction*>(action) ||
           dynamic_cast<CastBladeFlurryAction*>(action) || dynamic_cast<CastDivineStormAction*>(action) ||
           dynamic_cast<CastMultiShotAction*>(action) || dynamic_cast<CastChainLightningAction*>(action) ||
           dynamic_cast<CastHowlingBlastAction*>(action) || dynamic_cast<CastBloodBoilAction*>(action) ||
           dynamic_cast<CastPestilenceAction*>(action) || dynamic_cast<CastSeedOfCorruptionAction*>(action) ||
           dynamic_cast<CastHellfireAction*>(action) || dynamic_cast<CastTyphoonAction*>(action);
}

// One "[BPC402A]" line per bot at most every 30 s when the AoE ban holds only because Taldaram or Valanar is
// still in the bot's threat list (Keleseth is not): before #402 item 6 the ban was lifted in that case.
static void IccBpcAoeHeldDiag(Player* bot, Action* action)
{
    static std::mutex mtx;
    static std::unordered_map<uint64, uint32> lastLog;

    uint32 const now = getMSTime();
    {
        std::lock_guard<std::mutex> guard(mtx);
        if (lastLog.size() > 4000)
            lastLog.clear();

        uint32& last = lastLog[bot->GetGUID().GetRawValue()];
        if (last && getMSTimeDiff(last, now) < 30000)
            return;

        last = now ? now : 1;
    }

    LOG_INFO("playerbots", "[BPC402A] {} aoe {} held without keleseth in threat list", bot->GetName(),
             action->getName());
}

// #402 second report: in 25, while Valanar is empowered, ranged dps and melee bots hold the places of
// IccBpcEmpoweredVortexAction and do not walk to a target. A melee bot cannot hit Valanar 12 yards away from his tank,
// and a bot that runs in breaks the 12 yards of Empowered Shock Vortex for the whole group. Only plain movement is
// held: attacking from where the bot stands, the vortex places, AoE avoidance and the Ball of Flame go on. Healers,
// tanks, bomb-assigned bots and the bot chased by a ball are not held. Checked before the Keleseth branch: the hold
// must not depend on Keleseth being in this bot's threat list.
static bool IccBpcValanarPlaceHold(PlayerbotAI* botAI, Player* bot, Unit* valanar, Action* action)
{
    if (!dynamic_cast<MovementAction*>(action) || dynamic_cast<AttackAction*>(action) ||
        dynamic_cast<IccBpcEmpoweredVortexAction*>(action) || dynamic_cast<AvoidAoeAction*>(action) ||
        dynamic_cast<IccBpcBallOfFlameAction*>(action))
        return false;

    if (!valanar || !bot->GetMap()->Is25ManRaid() || PlayerbotAI::IsTank(bot) || PlayerbotAI::IsHeal(bot))
        return false;

    if (!botAI->GetAura("Invocation of Blood", valanar))
        return false;

    if (IccBpcAssignedKineticBomb(botAI))
        return false;

    Unit* chasingBall = nullptr;
    if (IccBpcBallOfFlameVictim(bot, &chasingBall) == bot && chasingBall)
        return false;

    return true;
}

float IccBpcAssistMultiplier::GetValue(Action* action)
{
    if (dynamic_cast<MovementAction*>(action) && !dynamic_cast<AttackAction*>(action) &&
        IccBpcValanarPlaceHold(botAI, bot, AI_VALUE2(Unit*, "find target", "prince valanar"), action))
        return 0.0f;

    Unit* keleseth = AI_VALUE2(Unit*, "find target", "prince keleseth");
    if (!keleseth)
    {
        // #402 item 6: the AoE ban holds while any prince is present, not only Keleseth. The rest of this
        // multiplier stays tied to Keleseth as before.
        if (IccBpcIsBannedAoeAction(action) && IccAnyBloodPrincePresent(botAI))
        {
            IccBpcAoeHeldDiag(bot, action);
            return 0.0f;
        }

        return 1.0f;
    }

    if (IccBpcIsBannedAoeAction(action))
        return 0.0f;

    if (PlayerbotAI::IsTank(bot) &&
        (dynamic_cast<AttackRtiTargetAction*>(action) || dynamic_cast<TankAssistAction*>(action)))
    {
        if (Group* group = bot->GetGroup())
        {
            for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
            {
                Player* member = itr->GetSource();
                if (member && member->IsAlive() && PlayerbotAI::IsAssistTank(member))
                    return 0.0f;
            }
        }
    }

    Aura* aura = botAI->GetAura("Shadow Prison", bot, false, true);

    // Empowered Shock Vortex and a chasing Ball of Flame come before the bomb assignment: a bot on a
    // Kinetic Bomb used to keep shooting it during the vortex cast (hits every ally within 12 yards of
    // each player) and while a ball was chasing it.
    Unit* valanar = AI_VALUE2(Unit*, "find target", "prince valanar");
    if (valanar && valanar->HasUnitState(UNIT_STATE_CASTING) &&
        (valanar->FindCurrentSpellBySpellId(SPELL_EMPOWERED_SHOCK_VORTEX1) ||
         valanar->FindCurrentSpellBySpellId(SPELL_EMPOWERED_SHOCK_VORTEX2) ||
         valanar->FindCurrentSpellBySpellId(SPELL_EMPOWERED_SHOCK_VORTEX3) ||
         valanar->FindCurrentSpellBySpellId(SPELL_EMPOWERED_SHOCK_VORTEX4)))
    {
        if (dynamic_cast<AvoidAoeAction*>(action) || dynamic_cast<IccBpcEmpoweredVortexAction*>(action))
            return 1.0f;
        else
            return 0.0f;
    }

    Unit* chasingBall = nullptr;
    bool const chasedByBall = IccBpcBallOfFlameVictim(bot, &chasingBall) == bot && chasingBall;
    if (chasedByBall)
    {
        if (dynamic_cast<IccBpcBallOfFlameAction*>(action))
            return 1.0f;

        // The chased bot leads the ball away and must not be pulled back to the raid (or flee the Inferno
        // Flame it is meant to lead). It keeps casting and healing: only movement, the bomb and target
        // switching are blocked; it used to be frozen completely (every action but this one at 0).
        if (dynamic_cast<IccBpcKineticBombAction*>(action) || dynamic_cast<MovementAction*>(action) ||
            dynamic_cast<DpsAssistAction*>(action) || dynamic_cast<TankAssistAction*>(action))
            return 0.0f;
    }

    // Melee soaking the Ball of Inferno Flame (10-player only, see IccBpcBallOfFlameAction) must not be
    // pushed away from it by the generic AoE avoidance, which outranks the soak and pulled them back.
    if (!chasedByBall && chasingBall && chasingBall->GetEntry() == NPC_BALL_OF_INFERNO_FLAME &&
        dynamic_cast<AvoidAoeAction*>(action) && botAI->IsMelee(bot) && !botAI->IsTank(bot) &&
        bot->GetExactDist2d(chasingBall) <= 12.0f)
    {
        Difficulty const raidDiff = bot->GetRaidDifficulty();
        if (raidDiff != RAID_DIFFICULTY_25MAN_NORMAL && raidDiff != RAID_DIFFICULTY_25MAN_HEROIC)
            return 0.0f;
    }

    // Bomb assignment check (done early so it can override shadow prison stack limits), the same rule as
    // IccBpcKineticBombAction uses
    Unit* const assignedBomb = IccBpcAssignedKineticBomb(botAI);

    // Bomb-assigned bot: block target switching and non-bomb BPC actions, allow combat rotation
    if (assignedBomb)
    {
        if (dynamic_cast<IccBpcKineticBombAction*>(action) || dynamic_cast<AvoidAoeAction*>(action))
            return 1.0f;

        // A long cast, a channel or a pet summon started now would outlast the fall
        if (IccBpcIsBombLow(assignedBomb) && dynamic_cast<CastSpellAction*>(action))
            return 0.0f;

        // The bomb action does the walking
        if (dynamic_cast<ReachTargetAction*>(action))
            return 0.0f;

        if (dynamic_cast<DpsAssistAction*>(action) || dynamic_cast<TankAssistAction*>(action) ||
            dynamic_cast<AttackRtiTargetAction*>(action) || dynamic_cast<IccBpcEmpoweredVortexAction*>(action) ||
            dynamic_cast<IccBpcBallOfFlameAction*>(action) || dynamic_cast<CombatFormationMoveAction*>(action) ||
            dynamic_cast<FollowAction*>(action))
            return 0.0f;
    }

    // Shadow prison movement block (non-bomb bots use normal 12 stack limit).
    // AttackAction derives from MovementAction, so it must be excluded here or
    // bots stop attacking entirely (not just repositioning) once stacked high.
    // ReachTargetAction (and ReachMeleeAction, which derives from it) is what
    // actually walks a ranged/caster bot into range of a new target - Attack()
    // alone does not move them - so it must be excluded too or they can never
    // close distance on a newly marked target while stacked.
    if (aura && aura->GetStackAmount() > (PlayerbotAI::IsTank(bot) ? 18 : 12) &&
        dynamic_cast<MovementAction*>(action) && !dynamic_cast<AttackAction*>(action) &&
        !dynamic_cast<ReachTargetAction*>(action))
        return 0.0f;

    // For assist tank during BPC fight
    if (PlayerbotAI::IsAssistTank(bot) && !(aura && aura->GetStackAmount() > 18))
    {
        // Allow BPC-specific actions
        if (dynamic_cast<IccBpcKelesethTankAction*>(action))
            return 1.0f;

        // Disable normal assist behavior
        if (dynamic_cast<TankAssistAction*>(action) ||
            dynamic_cast<FleeAction*>(action) ||
            dynamic_cast<CastConsecrationAction*>(action))
            return 0.0f;
    }

    return 1.0f;
}

//BQL
float IccBqlMultiplier::GetValue(Action* action)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "blood-queen lana'thel");
    if (!boss)
        return 1.0f;

    Aura* aura2 = botAI->GetAura("Swarming Shadows", bot);
    Aura* aura = botAI->GetAura("Frenzied Bloodthirst", bot);

    if (PlayerbotAI::IsRanged(bot))
        if (dynamic_cast<AvoidAoeAction*>(action) || dynamic_cast<FleeAction*>(action) ||
            dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<CastDisengageAction*>(action))
            return 0.0f;

    // If bot has Pact of Darkfallen aura, return 0 for all other actions
    if (bot->HasAura(SPELL_PACT_OF_THE_DARKFALLEN))
    {
        if (dynamic_cast<IccBqlPactOfDarkfallenAction*>(action))
            return 1.0f; // Allow Pact of Darkfallen action
        else
            return 0.0f; // Cancel all other actions when we need to handle Pact of Darkfallen
    }

    // Air phase: block movement/chase actions, allow combat rotation (attacks/heals)
    if (((boss->GetPositionZ() - ICC_BQL_CENTER_POSITION.GetPositionZ()) > 5.0f) && !aura)
    {
        if (dynamic_cast<AvoidAoeAction*>(action) || dynamic_cast<FleeAction*>(action) ||
            dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<CastDisengageAction*>(action) ||
            dynamic_cast<ReachMeleeAction*>(action) || dynamic_cast<ReachTargetAction*>(action))
            return 0.0f;
    }

    // If bot has frenzied bloodthirst, allow highest priority for bite action
    if (aura) // If bot has frenzied bloodthirst
    {
        if (dynamic_cast<IccBqlVampiricBiteAction*>(action))
            return 1.0f;
        else
            return 0.0f;
    }

    if (aura2 && !aura)
    {
        if (dynamic_cast<IccBqlGroupPositionAction*>(action))
            return 1.0f;
        else
            return 0.0f;  // Cancel all other actions when we need to handle Swarming Shadows
    }

    if ((boss->GetExactDist2d(ICC_BQL_TANK_POSITION.GetPositionX(), ICC_BQL_TANK_POSITION.GetPositionY()) > 10.0f) &&
        PlayerbotAI::IsRanged(bot) && !((boss->GetPositionZ() - bot->GetPositionZ()) > 5.0f))
    {
        if (dynamic_cast<FleeAction*>(action) || dynamic_cast<CombatFormationMoveAction*>(action))
            return 0.0f;
    }

    return 1.0f;
}

//VDW
float IccValithriaDreamCloudMultiplier::GetValue(Action* action)
{
    Unit* boss = bot->FindNearestCreature(NPC_VALITHRIA_DREAMWALKER, 60.0f);

    Aura* twistedNightmares = botAI->GetAura("Twisted Nightmares", bot);
    Aura* emeraldVigor = botAI->GetAura("Emerald Vigor", bot);

    if (!boss && !bot->HasAura(SPELL_DREAM_STATE))
        return 1.0f;

    if (dynamic_cast<FollowAction*>(action) || dynamic_cast<CombatFormationMoveAction*>(action))
        return 0.0f;

    // Zombie victim: only the kite action runs. Blocks combat/movement so bot
    // doesn't try to attack/cast/move toward marks while being chased.
    if (boss && !PlayerbotAI::IsTank(bot))
    {
        Creature* attackingZombie = nullptr;
        std::list<Creature*> zombies;
        bot->GetCreatureListWithEntryInGrid(zombies, NPC_BLISTERING_ZOMBIE, 60.0f);
        for (Creature* z : zombies)
        {
            if (z && z->IsAlive() && z->GetVictim() == bot)
            {
                attackingZombie = z;
                break;
            }
        }
        if (attackingZombie)
        {
            if (dynamic_cast<IccValithriaZombieKiteAction*>(action))
                return 1.0f;
            return 0.0f;
        }
    }

    if (PlayerbotAI::IsTank(bot))
    {
        if (dynamic_cast<AttackRtiTargetAction*>(action))
            return 0.0f;
    }
    else
    {
        // Non-tanks must strictly follow RTI marks. Block generic assist actions
        // so bots never attack unmarked adds; AttackRtiTargetAction drives them to
        // skull/cross targets set by HandleMarkingLogic.
        if (dynamic_cast<TankAssistAction*>(action))
            return 0.0f;

        // Melee bots must not engage Blistering Zombies (one-shot melee swing).
        // Only ranged DPS handle them. If RTI/current target is a zombie, block
        // attack actions so melee falls through to other priorities.
        if (!PlayerbotAI::IsRangedDps(bot) && !PlayerbotAI::IsHeal(bot))
        {
            Unit* victim = bot->GetVictim();
            bool victimIsZombie = victim && victim->GetEntry() == NPC_BLISTERING_ZOMBIE;

            bool rtiIsZombie = false;
            if (Group* group = bot->GetGroup())
            {
                ObjectGuid rtiGuid = group->GetTargetIcon(RtiTargetValue::skullIndex);
                if (!rtiGuid.IsEmpty())
                {
                    Unit* rtiUnit = ObjectAccessor::GetUnit(*bot, rtiGuid);
                    if (rtiUnit && rtiUnit->GetEntry() == NPC_BLISTERING_ZOMBIE)
                        rtiIsZombie = true;
                }
            }

            if (victimIsZombie || rtiIsZombie)
            {
                if (dynamic_cast<AttackRtiTargetAction*>(action) ||
                    dynamic_cast<DpsAssistAction*>(action))
                    return 0.0f;
            }
        }
    }

    if (PlayerbotAI::IsHeal(bot) && (twistedNightmares || emeraldVigor))
        if (dynamic_cast<DpsAssistAction*>(action) || dynamic_cast<AttackRtiTargetAction*>(action))
            return 0.0f;

    if (bot->HasAura(SPELL_DREAM_STATE) && !bot->HealthBelowPct(50))
    {
        if (dynamic_cast<IccValithriaDreamCloudAction*>(action))
            return 1.0f; // Allow Dream Cloud action
        else
            return 0.0f; // Cancel all other actions when we need to handle Dream Cloud
    }

    return 1.0f;

}

//SINDRAGOSA

float IccSindragosaMultiplier::GetValue(Action* action)
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
        return 1.0f;

    // HoT support is an instant cast that never moves the bot. Always allow so
    // beaconed targets stay topped up across air phase, blistering cold cast,
    // phase 3 tank lockdown, and other "everything else 0.0f" branches below.
    if (dynamic_cast<IccSindragosaHotAction*>(action))
        return 1.0f;

    // Tanks never chase raid icons; they stay on the boss at the tank spot.
    if (PlayerbotAI::IsTank(bot) && dynamic_cast<AttackRtiTargetAction*>(action))
        return 0.0f;

    Aura* aura = botAI->GetAura("Unchained Magic", bot, false, true);

    Difficulty diff = bot->GetRaidDifficulty();

    if (boss->HealthBelowPct(95))
    {
        if (dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<FleeAction*>(action) ||
            dynamic_cast<FollowAction*>(action) || dynamic_cast<CastStarfallAction*>(action))
            return 0.0f;
    }

    if (aura && (diff == RAID_DIFFICULTY_10MAN_HEROIC || diff == RAID_DIFFICULTY_25MAN_HEROIC) &&
        !dynamic_cast<IccSindragosaFrostBombAction*>(action))
    {
        if (dynamic_cast<MovementAction*>(action) || dynamic_cast<IccSindragosaUnchainedMagicAction*>(action))
            return 1.0f;
        else
            return 0.0f;
    }

    // Check if boss is casting blistering cold (using both normal and heroic spell IDs)
    if (boss->HasUnitState(UNIT_STATE_CASTING) && IccBossCastingBlisteringCold(boss))
    {
        // If this is the blistering cold action, give it highest priority
        if (dynamic_cast<IccSindragosaBlisteringColdAction*>(action) ||
            dynamic_cast<HealPartyMemberAction*>(action) ||
            dynamic_cast<ReachPartyMemberToHealAction*>(action))
            return 1.0f;

        // If already safe (> 33 yards), block only movement that would bring
        // the bot back in, but keep DPS/healing going.
        bool const safe = bot->GetExactDist2d(boss) >= 33.0f;
        if (safe && (PlayerbotAI::IsRanged(bot) || PlayerbotAI::IsHeal(bot)))
        {
            if (dynamic_cast<MovementAction*>(action))
                return 0.0f;
            return 1.0f;
        }

        // Disable all other actions while blistering cold is casting
        return 0.0f;
    }

    // Highest priority if we have beacon
    if (bot->HasAura(SPELL_FROST_BEACON))
    {
        if (dynamic_cast<IccSindragosaFrostBeaconAction*>(action))
            return 1.0f;
        else
            return 0.0f;
    }

    bool anyoneHasFrostBeacon = IccAnyGroupMemberHasAura(bot, SPELL_FROST_BEACON);

    if (anyoneHasFrostBeacon && boss &&
        boss->GetExactDist2d(ICC_SINDRAGOSA_FLYING_POSITION.GetPositionX(),
                             ICC_SINDRAGOSA_FLYING_POSITION.GetPositionY()) < 30.0f &&
        !boss->HealthBelowPct(25) && !boss->HealthAbovePct(99))
    {
        if (dynamic_cast<IccSindragosaFrostBeaconAction*>(action))
            return 1.0f;
        else
            return 0.0f;
    }

    if (anyoneHasFrostBeacon && !PlayerbotAI::IsTank(bot))
    {
        if (dynamic_cast<IccSindragosaGroupPositionAction*>(action))
            return 0.0f;
    }

    // Pin healers at the LOS2 hide spot while the hide is in effect (last
    // phase, tomb up, no beacon). A beacon releases the pin so healers can
    // reposition with the raid.
    if (PlayerbotAI::IsHeal(bot) && dynamic_cast<MovementAction*>(action) && !anyoneHasFrostBeacon &&
        boss->HealthBelowPct(35) &&
        bot->GetExactDist2d(ICC_SINDRAGOSA_LOS2_POSITION.GetPositionX(),
                            ICC_SINDRAGOSA_LOS2_POSITION.GetPositionY()) <= 2.0f &&
        !IccGetCreaturesByEntries(bot, {NPC_TOMB1, NPC_TOMB2, NPC_TOMB3, NPC_TOMB4}, 150.0f).empty())
        return 0.0f;

    // Last phase with a beacon out: only ranged DPS burn the tomb. Melee and
    // healers reposition (via FrostBeaconAction) instead of chasing the skull.
    if (anyoneHasFrostBeacon && boss->HealthBelowPct(35) && !PlayerbotAI::IsTank(bot) &&
        !(PlayerbotAI::IsRanged(bot) && !PlayerbotAI::IsHeal(bot)) && dynamic_cast<AttackAction*>(action))
        return 0.0f;

    if (!PlayerbotAI::IsTank(bot) && boss && boss->HealthBelowPct(35))
    {
        if (dynamic_cast<IccSindragosaGroupPositionAction*>(action))
            return 0.0f;
    }

    if (boss && PlayerbotAI::IsTank(bot))
    {
        if (boss->HealthBelowPct(35))
        {
            // #297: last phase blocks every action except positioning for tanks; a druid tank that lost
            // bear form (tomb, beacon, blistering cold) could not shift back until the boss died.
            if (dynamic_cast<CastDireBearFormAction*>(action) || dynamic_cast<CastBearFormAction*>(action))
                return 1.0f;

            // Assist tank: hold the tank position and face the boss only, never
            // chase the marked tomb. A beaconed assist tank returns at the Frost
            // Beacon branch above and moves to its beacon spot instead.
            if (!PlayerbotAI::IsMainTank(bot))
            {
                if (dynamic_cast<IccSindragosaGroupPositionAction*>(action) ||
                    dynamic_cast<TankFaceAction*>(action))
                    return 1.0f;
                return 0.0f;
            }

            if (dynamic_cast<TankFaceAction*>(action) ||
                dynamic_cast<AttackAction*>(action) || dynamic_cast<MovementAction*>(action))
                return 1.0f;
            else
                return 0.0f;
        }
    }

    if (boss && boss->GetExactDist2d(ICC_SINDRAGOSA_FLYING_POSITION.GetPositionX(), ICC_SINDRAGOSA_FLYING_POSITION.GetPositionY()) < 30.0f && !boss->HealthBelowPct(25) && !boss->HealthAbovePct(99))
    {
        if (dynamic_cast<IccSindragosaFrostBombAction*>(action))
            return 1.0f;

        if (dynamic_cast<FollowAction*>(action) || dynamic_cast<IccSindragosaBlisteringColdAction*>(action) ||
            dynamic_cast<IccSindragosaChilledToTheBoneAction*>(action) || dynamic_cast<IccSindragosaMysticBuffetAction*>(action) ||
            dynamic_cast<IccSindragosaFrostBeaconAction*>(action) || dynamic_cast<IccSindragosaUnchainedMagicAction*>(action) ||
            dynamic_cast<FleeAction*>(action) || dynamic_cast<CastDisengageAction*>(action) || dynamic_cast<PetAttackAction*>(action) ||
            dynamic_cast<IccSindragosaGroupPositionAction*>(action) || dynamic_cast<TankAssistAction*>(action) ||
            dynamic_cast<DpsAoeAction*>(action) || dynamic_cast<CastHurricaneAction*>(action) ||
            dynamic_cast<CastVolleyAction*>(action) || dynamic_cast<CastBlizzardAction*>(action) ||
            dynamic_cast<CastStarfallAction*>(action) || dynamic_cast<FanOfKnivesAction*>(action) ||
            dynamic_cast<CastWhirlwindAction*>(action) || dynamic_cast<CastMindSearAction*>(action) ||
            dynamic_cast<CastMagmaTotemAction*>(action) || dynamic_cast<CastConsecrationAction*>(action) ||
            dynamic_cast<CastFlamestrikeAction*>(action) || dynamic_cast<CastExplosiveTrapAction*>(action) ||
            dynamic_cast<CastExplosiveShotBaseAction*>(action) || dynamic_cast<CastBlinkBackAction*>(action))
            return 0.0f;
    }

    return 1.0f;
}

float IccLichKingAddsMultiplier::GetValue(Action* action)
{
    Unit* terenas = bot->FindNearestCreature(NPC_TERENAS_MENETHIL_HC, 30.0f);
    if (terenas)
    {
        // Warlocks and melee stay functional (movement + adds action only)
        if (PlayerbotAI::IsMelee(bot) || bot->getClass() == CLASS_WARLOCK)
        {
            if (dynamic_cast<MovementAction*>(action) || dynamic_cast<IccLichKingAddsAction*>(action))
                return 1.0f;
            return 0.0f;
        }

        // Main tank near another tank: suppress movement jitter
        Unit* mainTank = AI_VALUE(Unit*, "main tank");
        if (!PlayerbotAI::IsMainTank(bot) && mainTank && bot->GetExactDist2d(mainTank) < 2.0f &&
            dynamic_cast<MovementAction*>(action))
            return 0.0f;

        // Suppress all these regardless of role
        if (dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<FollowAction*>(action) ||
            dynamic_cast<FleeAction*>(action) || dynamic_cast<CastBlinkBackAction*>(action) ||
            dynamic_cast<CastDisengageAction*>(action) || dynamic_cast<CastChargeAction*>(action) ||
            dynamic_cast<CastFeralChargeBearAction*>(action) || dynamic_cast<CastIceBlockAction*>(action) ||
            dynamic_cast<CastRevivePetAction*>(action) || dynamic_cast<TankAssistAction*>(action) ||
            dynamic_cast<CastArmyOfTheDeadAction*>(action))
            return 0.0f;

        return 1.0f;
    }

    Unit* boss = IccFindLichKing(botAI);
    if (!boss)
        return 1.0f;

    // Allow cure actions only after a brief delay so the plague can spread once
    if (dynamic_cast<CurePartyMemberAction*>(action) || dynamic_cast<CastCleanseDiseaseAction*>(action) ||
        dynamic_cast<CastCleanseDiseaseOnPartyAction*>(action) ||
        dynamic_cast<CastCleanseSpiritCurseOnPartyAction*>(action) || dynamic_cast<CastCleanseSpiritAction*>(action))
    {
        Unit* boss = IccFindLichKing(botAI);
        if (!boss)
            return 1.0f;

        Group* group = bot->GetGroup();
        if (!group)
            return 1.0f;

        static constexpr float DELIVER_RANGE = 3.0f;
        static constexpr std::array<uint32, 4> HorrorEntries = {NPC_SHAMBLING_HORROR1, NPC_SHAMBLING_HORROR2,
                                                                NPC_SHAMBLING_HORROR3, NPC_SHAMBLING_HORROR4};

        // Check whether any Shambling Horror is alive anywhere in the encounter
        auto const anyHorrorAlive = [&]() -> bool
        {
            GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
            for (ObjectGuid const& guid : npcs)
            {
                Unit* unit = botAI->GetUnit(guid);
                if (!unit || !unit->IsAlive())
                    continue;

                uint32 const entry = unit->GetEntry();
                if (entry == NPC_SHAMBLING_HORROR1 || entry == NPC_SHAMBLING_HORROR2 ||
                    entry == NPC_SHAMBLING_HORROR3 || entry == NPC_SHAMBLING_HORROR4)
                    return true;
            }
            return false;
        };

        bool anyPlagued = false;
        bool allDelivered = true;

        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || !member->IsAlive())
                continue;

            if (!botAI->HasAura("Necrotic Plague", member))
                continue;

            anyPlagued = true;

            bool nearHorror = false;
            for (uint32 const entry : HorrorEntries)
            {
                Creature* horror = member->FindNearestCreature(entry, DELIVER_RANGE);
                if (horror && horror->IsAlive())
                {
                    nearHorror = true;
                    break;
                }
            }

            if (!nearHorror)
            {
                allDelivered = false;
                break;
            }
        }

        if (!anyPlagued)
            return 1.0f;

        // No Horror alive at all — allow immediate dispel to prevent
        // uncontrolled spread wiping the raid
        if (!anyHorrorAlive())
            return 1.0f;

        // Horrors exist but not everyone has delivered yet — suppress cures
        return allDelivered ? 1.0f : 0.0f;
    }

    if (dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<FollowAction*>(action) ||
        dynamic_cast<CastBlinkBackAction*>(action) || dynamic_cast<CastDisengageAction*>(action))
        return 0.0f;

    // Hunters may flee (kite mechanics); everyone else stays put
    if (dynamic_cast<FleeAction*>(action) && bot->getClass() != CLASS_HUNTER)
        return 0.0f;

    if (boss->HealthAbovePct(71))
    {
        // Assist tank targeting is fully managed by HandleAssistTankAddManagement —
        // suppress generic target-switching actions so they don't override it.
        if (PlayerbotAI::IsAssistTank(bot) &&
            (dynamic_cast<TankAssistAction*>(action) || dynamic_cast<AttackRtiTargetAction*>(action) ||
             dynamic_cast<DpsAssistAction*>(action)))
            return 0.0f;

        if (!PlayerbotAI::IsTank(bot) && dynamic_cast<CastConsecrationAction*>(action))
            return 0.0f;

        if (dynamic_cast<DpsAoeAction*>(action) || dynamic_cast<CastHurricaneAction*>(action) ||
            dynamic_cast<CastVolleyAction*>(action) || dynamic_cast<CastBlizzardAction*>(action) ||
            dynamic_cast<CastStarfallAction*>(action) || dynamic_cast<FanOfKnivesAction*>(action) ||
            dynamic_cast<CastWhirlwindAction*>(action) || dynamic_cast<CastMindSearAction*>(action) ||
            dynamic_cast<CastMagmaTotemAction*>(action) || dynamic_cast<CastFlamestrikeAction*>(action) ||
            dynamic_cast<CastExplosiveTrapAction*>(action) || dynamic_cast<CastExplosiveShotBaseAction*>(action) ||
            dynamic_cast<CastArmyOfTheDeadAction*>(action))
            return 0.0f;
    }

    if (IccBossHasRemorselessWinter(boss))
    {
        // Winter action and facing take priority
        if (dynamic_cast<IccLichKingWinterAction*>(action) || dynamic_cast<SetFacingTargetAction*>(action))
            return 1.0f;

        // Staging window: while boss is casting Winter, non-tanks must commit
        // to the staging move. Only heals are allowed; everything else blocked.
        if (IccBossCastingRemorselessWinter(boss) && !PlayerbotAI::IsTank(bot))
        {
            if (dynamic_cast<HealPartyMemberAction*>(action) ||
                dynamic_cast<ReachPartyMemberToHealAction*>(action))
                return 1.0f;
            return 0.0f;
        }

        // Sphere-targeted bot holds at the winter midpoint spot: block all other movement
        if (!PlayerbotAI::IsTank(bot) && dynamic_cast<MovementAction*>(action))
        {
            GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
            for (ObjectGuid const& guid : npcs)
            {
                uint32 const entry = guid.GetEntry();
                if (entry != NPC_ICE_SPHERE1 && entry != NPC_ICE_SPHERE2 &&
                    entry != NPC_ICE_SPHERE3 && entry != NPC_ICE_SPHERE4)
                    continue;

                Unit* sphere = botAI->GetUnit(guid);
                if (!sphere || !sphere->IsAlive())
                    continue;

                if (sphere->GetVictim() == bot)
                    return 0.0f;
            }
        }

        // Adds action is suppressed during winter
        if (dynamic_cast<IccLichKingAddsAction*>(action))
            return 0.0f;

        if (dynamic_cast<CastArmyOfTheDeadAction*>(action))
            return 0.0f;

        // Assist tank should not pick up adds independently during winter
        if (PlayerbotAI::IsAssistTank(bot) && dynamic_cast<TankAssistAction*>(action))
            return 0.0f;

        // MT movement is owned by the winter hold logic; reach actions chase
        // far taunt targets and tug him off the hold spot (adds come to him).
        if (PlayerbotAI::IsMainTank(bot) &&
            (dynamic_cast<ReachMeleeAction*>(action) || dynamic_cast<ReachSpellAction*>(action) ||
             dynamic_cast<ReachTargetAction*>(action)))
            return 0.0f;

        // Suppress movement/attack toward the boss if we are far away
        Unit* currentTarget = AI_VALUE(Unit*, "current target");
        if (currentTarget && currentTarget == boss && bot->GetDistance2d(boss) > 50.0f)
        {
            if (dynamic_cast<ReachSpellAction*>(action) ||
                dynamic_cast<ReachMeleeAction*>(action) || dynamic_cast<ReachTargetAction*>(action) ||
                dynamic_cast<TankAssistAction*>(action) || dynamic_cast<DpsAssistAction*>(action))
                return 0.0f;
        }

        // Suppress movement toward boss/sphere — but allow target-switching actions
        // (DpsAssistAction, AttackRtiTargetAction) so bots can pick up skull-marked adds.
        if (currentTarget &&
            (currentTarget == boss || currentTarget->GetEntry() == NPC_ICE_SPHERE1 ||
             currentTarget->GetEntry() == NPC_ICE_SPHERE2 ||
             currentTarget->GetEntry() == NPC_ICE_SPHERE3 || currentTarget->GetEntry() == NPC_ICE_SPHERE4))
        {
            if (dynamic_cast<ReachMeleeAction*>(action) || dynamic_cast<ReachSpellAction*>(action) ||
                dynamic_cast<ReachTargetAction*>(action) || dynamic_cast<TankAssistAction*>(action))
                return 0.0f;
        }
    }

    if (PlayerbotAI::IsRanged(bot) && !botAI->GetAura("Harvest Soul", bot, false, false))
    {
        GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
        bool defilePresent = false;
        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (unit && unit->IsAlive() && unit->GetEntry() == DEFILE_NPC_ID)
            {
                defilePresent = true;
                break;
            }
        }

        if (defilePresent && (dynamic_cast<CombatFormationMoveAction*>(action) || dynamic_cast<FollowAction*>(action) ||
                              dynamic_cast<FleeAction*>(action) || dynamic_cast<MoveRandomAction*>(action) ||
                              dynamic_cast<MoveFromGroupAction*>(action)))
            return 0.0f;
    }

    if (PlayerbotAI::IsAssistTank(bot) && boss->HealthAbovePct(71))
    {
        Unit* currentTarget = AI_VALUE(Unit*, "current target");
        if (currentTarget && currentTarget == boss && dynamic_cast<AttackRtiTargetAction*>(action))
            return 0.0f;
    }

    return 1.0f;
}

float IccLichKingSpiritBombMultiplier::GetValue(Action* action)
{
    if (!IccLichKingSpiritBombAction::IsBombThreatActive(botAI, bot))
        return 1.0f;

    // Allowlist: only the avoidance move and facing run during a bomb threat.
    // Everything else is suppressed so the avoidance move sticks.
    if (dynamic_cast<IccLichKingSpiritBombAction*>(action) ||
        dynamic_cast<SetFacingTargetAction*>(action))
        return 1.0f;

    return 0.0f;
}
