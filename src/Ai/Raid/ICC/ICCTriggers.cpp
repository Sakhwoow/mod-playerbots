/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ICCTriggers.h"
#include "Engine.h"
#include "GenericTriggers.h"
#include "GridNotifiers.h"
#include "ICCActions.h"
#include "ICCScripts.h"
#include "InstanceScript.h"
#include "NearestNpcsValue.h"
#include "ObjectAccessor.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Trigger.h"
#include "Vehicle.h"

#include <mutex>
#include <unordered_map>
#include <unordered_set>

//Lord Marrogwar

// Diagnostics only (#347): changes no behaviour. Grep "[LM347]" in Playerbots.log.
// Writes one line per bot per 3 s while the bot stands in Coldflame (69146 / 70823 / 70824 / 70825),
// so that a raid where bots "stand in the fire and do not leave" shows which link is broken:
// no "avoid aoe" strategy (avoid=0), no real-player master (cmaster=0), the area-debuff aura not seen
// (adebuff=0), a stuck bot (rooted, impaled, in a vehicle) or a bot that is simply not moving (moving=0).
// The per-bot throttle map is shared by all raids, so it is guarded by a mutex.
static void IccLmColdflameDiag(Player* bot, PlayerbotAI* botAI, Unit* boss, AiObjectContext* context)
{
    static constexpr uint32 coldflameAuras[] = {69146, 70823, 70824, 70825};

    uint32 hitSpell = 0;
    for (uint32 const spellId : coldflameAuras)
    {
        if (bot->HasAura(spellId))
        {
            hitSpell = spellId;
            break;
        }
    }
    if (!hitSpell || !bot->IsAlive())
        return;

    static std::mutex lock;
    static std::unordered_map<uint64, uint32> lastLog;
    uint32 const now = getMSTime();
    {
        std::lock_guard<std::mutex> guard(lock);
        uint32& last = lastLog[bot->GetGUID().GetRawValue()];
        if (last && now - last < 3000)
            return;
        last = now;
    }

    Aura* const areaAura = context->GetValue<Aura*>("area debuff")->Get();
    float areaRadius = 0.0f;
    if (areaAura && areaAura->GetType() == DYNOBJ_AURA_TYPE && areaAura->GetDynobjOwner())
        areaRadius = areaAura->GetDynobjOwner()->GetRadius();

    float nearestFlame = -1.0f;
    uint32 flames = 0;
    std::list<Creature*> coldflames;
    bot->GetCreatureListWithEntryInGrid(coldflames, NPC_COLDFLAME, 60.0f);
    for (Creature* c : coldflames)
    {
        ++flames;
        float const d = bot->GetExactDist2d(c);
        if (nearestFlame < 0.0f || d < nearestFlame)
            nearestFlame = d;
    }

    LastMovement& lastMove = context->GetValue<LastMovement&>("last movement")->Get();
    float patchDist = -1.0f;
    if (areaAura && areaAura->GetType() == DYNOBJ_AURA_TYPE && areaAura->GetDynobjOwner())
        patchDist = bot->GetExactDist2d(areaAura->GetDynobjOwner());
    LOG_INFO("playerbots", "[LM347] pos instance={} bot={} ms={} x={:.1f} y={:.1f} patch={:.1f} prio={} wait={:.0f}",
             bot->GetInstanceId(), bot->GetName(), now, bot->GetPositionX(), bot->GetPositionY(), patchDist,
             static_cast<uint32>(lastMove.priority),
             lastMove.lastdelayTime + lastMove.msTime > now ? lastMove.lastdelayTime + lastMove.msTime - now : 0.0f);

    LOG_INFO("playerbots",
             "[LM347] instance={} diff={} bot={} cls={} tank={} melee={} spell={} avoid={} cmaster={} adebuff={} "
             "aradius={:.1f} moving={} root={} stun={} impaled={} vehicle={} storm={} flames={} nflame={:.1f} "
             "boss={:.0f} hp={:.0f}",
             bot->GetInstanceId(), static_cast<uint32>(bot->GetRaidDifficulty()), bot->GetName(),
             static_cast<uint32>(bot->getClass()), PlayerbotAI::IsTank(bot) ? 1 : 0,
             PlayerbotAI::IsMelee(bot) ? 1 : 0, hitSpell, botAI->HasStrategy("avoid aoe", BOT_STATE_COMBAT) ? 1 : 0,
             botAI->HasGameClientMaster() ? 1 : 0, areaAura ? 1 : 0, areaRadius, bot->isMoving() ? 1 : 0,
             bot->HasRootAura() ? 1 : 0, bot->HasUnitFlag(UNIT_FLAG_STUNNED) ? 1 : 0,
             bot->HasAura(SPELL_LM_IMPALED) ? 1 : 0, bot->GetVehicle() ? 1 : 0,
             botAI->GetAura("Bone Storm", boss) ? 1 : 0, flames, nearestFlame, bot->GetExactDist2d(boss),
             bot->GetHealthPct());
}

bool IccLmTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "lord marrowgar");
    if (!boss)
        return false;

    IccStripExperienced(bot);
    IccLmColdflameDiag(bot, botAI, boss, context);

    return true;
}

//Lady Deathwhisper
bool IccDarkReckoningTrigger::IsActive()
{
    if (bot->HasAura(SPELL_DARK_RECKONING))
        return true;

    return false;
}

bool IccLadyDeathwhisperTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "lady deathwhisper");
    if (!boss)
        return false;

    return true;
}

//Gunship Battle
bool IccRottingFrostGiantTankPositionTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "rotting frost giant");
    if (!boss)
        return false;

    IccStripExperienced(bot);

    return true;
}

bool IccInCannonTrigger::IsActive()
{
    Unit* vehicleBase = bot->GetVehicleBase();
    Vehicle* vehicle = bot->GetVehicle();
    if (!vehicleBase || !vehicle)
        return false;

    uint32 entry = vehicleBase->GetEntry();
    return entry == NPC_CANNONA || entry == NPC_CANNONH;
}

bool IccGunshipCannonNearTrigger::IsActive()
{
    if (bot->GetVehicle())
        return false;

    Unit* mount1 = bot->FindNearestCreature(NPC_CANNONA, 60.0f);
    Unit* mount2 = bot->FindNearestCreature(NPC_CANNONH, 60.0f);

    if (!mount1 && !mount2)
        return false;

    // If cannons have Below Zero aura, don't try to enter them
    Unit* friendlyCannon = nullptr;
    if (mount1 && mount1->IsFriendlyTo(bot))
        friendlyCannon = mount1;
    else if (mount2 && mount2->IsFriendlyTo(bot))
        friendlyCannon = mount2;

    if (friendlyCannon && friendlyCannon->HasAura(SPELL_BELOW_ZERO))
        return false;

    if (!PlayerbotAI::IsDps(bot))
        return false;

    return true;
}

bool IccGunshipRocketJumpTrigger::IsActive()
{
    // Fast path: skip grid scan when gunship encounter is not active
    Map* map = bot->GetMap();
    if (!map || !map->IsDungeon())
        return false;
    InstanceScript* instance = ((InstanceMap*)map)->GetInstanceScript();
    if (!instance || instance->GetBossState(2 /* DATA_ICECROWN_GUNSHIP_BATTLE */) != IN_PROGRESS)
        return false;

    // #353: бот провалился под свой корабль (при взлёте или после обрыва прыжка). Пушки рядом уже нет,
    // капитана в 60 ярдах нет, и обычная ветка никогда не сработает. Включаем действие, оно вернёт бота на палубу.
    // Бот-пассажир корабля и бот над палубой сюда не попадают (см. IccGunshipBotFellBelowShip).
    if (IccGunshipBotFellBelowShip(bot, (bot->GetTeamId() == TEAM_ALLIANCE) ? ICC_GUNSHIP_ROCKET_JUMP_ALLY2
                                                                           : ICC_GUNSHIP_ROCKET_JUMP_HORDE2))
        return true;

    Unit* saurfang = bot->FindNearestCreature(NPC_HIGH_OVERLORD_SAURFANG, 60.0f);
    if (saurfang && saurfang->IsAlive() && saurfang->IsHostileTo(bot))
        return true;

    Unit* muradin = bot->FindNearestCreature(NPC_MURADIN_BRONZEBEARD, 60.0f);
    if (muradin && muradin->IsAlive() && muradin->IsHostileTo(bot))
        return true;

    return false;
}

bool IccGunshipRocketPackSetupTrigger::IsActive()
{
    // Fires any time a bot is standing on a friendly gunship deck, regardless of
    // combat state. Lets bots walk to Zafod and equip the rocket pack before the
    // encounter starts (and keep it ready if they acquire it mid-fight).
    Unit* cannonA = bot->FindNearestCreature(NPC_CANNONA, 60.0f);
    if (cannonA && cannonA->IsFriendlyTo(bot))
        return true;

    Unit* cannonH = bot->FindNearestCreature(NPC_CANNONH, 60.0f);
    if (cannonH && cannonH->IsFriendlyTo(bot))
        return true;

    return false;
}

//DBS
bool IccDbsTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "deathbringer saurfang");
    if (!boss)
        return false;

    IccStripExperienced(bot);

    return true;
}

bool IccDbsMainTankRuneOfBloodTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "deathbringer saurfang");

    if (!boss)
        return false;

    if (!PlayerbotAI::IsAssistTankOfIndex(bot, 0))
        return false;

    Unit* mt = AI_VALUE(Unit*, "main tank");
    if (!mt)
        return false;

    Aura* aura = botAI->GetAura("rune of blood", mt);
    if (!aura)
        return false;

    return true;
}

bool IccDogsTrigger::IsActive()
{
    if (AI_VALUE2(Unit*, "find target", "stinky") || AI_VALUE2(Unit*, "find target", "precious"))
        return true;

    return false;
}

//FESTERGUT
bool IccFestergutGroupPositionTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "festergut");
    if (!boss)
        return false;

    IccStripExperienced(bot);

    return true;
}

bool IccFestergutSporeTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "festergut");
    if (!boss || PlayerbotAI::IsTank(bot))
        return false;

    return IccAnyGroupMemberHasAura(bot, SPELL_GAS_SPORE);
}

bool IccFestergutAvoidMalleableGooTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "festergut");
    if (!boss)
        return false;

    // Tanks hold the boss at the fixed tank spot; goo can land on tanks but
    // moving would lose threat and let goo land on melee stack anyway.
    if (PlayerbotAI::IsTank(bot))
        return false;

    // During spore phase, position switching handles goo avoidance — free-dodge
    // would pull bots out of their assigned spore spots.
    if (IccAnyGroupMemberHasAura(bot, SPELL_GAS_SPORE))
        return false;

    constexpr uint32 impactLifetimeMs = 8000;
    constexpr float gooDangerRadius = 12.0f;

    uint32 now = getMSTime();
    float botX = bot->GetPositionX();
    float botY = bot->GetPositionY();
    ObjectGuid botGuid = bot->GetGUID();

    IcecrownHelpers::IccInstanceState& st = IcecrownHelpers::IccState(bot->GetMap()->GetInstanceId());

    for (auto const& impact : st.malleableGoo)
    {
        if (getMSTimeDiff(impact.castTime, now) > impactLifetimeMs)
            continue;
        float dx = botX - impact.position.GetPositionX();
        float dy = botY - impact.position.GetPositionY();
        if (dx * dx + dy * dy < gooDangerRadius * gooDangerRadius)
        {
            uint32 waitUntil = impact.castTime + impactLifetimeMs;
            auto& slot = st.festergutGooWaitUntil[botGuid];
            if (waitUntil > slot)
                slot = waitUntil;
            return true;
        }
    }

    auto it = st.festergutGooWaitUntil.find(botGuid);
    if (it != st.festergutGooWaitUntil.end())
    {
        if (now < it->second)
            return true;
        st.festergutGooWaitUntil.erase(it);
    }

    return false;
}

//ROTFACE
bool IccRotfaceTankPositionTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "rotface");
    if (!boss || !(PlayerbotAI::IsTank(bot) || PlayerbotAI::IsMelee(bot)))
        return false;

    IccStripExperienced(bot);

    return true;
}

bool IccRotfaceGroupPositionTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "rotface");
    if (!boss)
        return false;

    return true;
}

bool IccRotfaceMoveAwayFromExplosionTrigger::IsActive()
{
    Creature* boss = bot->FindNearestCreature(NPC_BIG_OOZE, 60.0f);
    bool castingNow = boss && boss->IsAlive() &&
        boss->HasUnitState(UNIT_STATE_CASTING) && boss->FindCurrentSpellBySpellId(SPELL_UNSTABLE_OOZE_EXPLOSION);

    if (castingNow)
    {
        _wasCasting = true;
        _castEndTime = 0;
        return true;
    }

    // Cast just ended — record the time
    if (_wasCasting)
    {
        _wasCasting = false;
        if (_castEndTime == 0)
            _castEndTime = time(nullptr);
    }

    // Stay active for 6 seconds after cast ended (2s wait + return movement)
    if (_castEndTime > 0 && time(nullptr) - _castEndTime < 6)
        return true;

    _castEndTime = 0;
    return false;
}

bool IccRotfaceAvoidVileGasTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "rotface");
    if (!boss)
        return false;

    uint32 const now = getMSTime();

    IcecrownHelpers::IccInstanceState& st = IcecrownHelpers::IccState(bot->GetMap()->GetInstanceId());
    bool const isVictim =
        st.rotfaceVileGas.victimGuid == bot->GetGUID() &&
        getMSTimeDiff(st.rotfaceVileGas.castTime, now) < 8000;
    if (isVictim)
        return true;

    if (botAI->HasAura("Vile Gas", bot))
        return true;

    auto const& waitMap = st.rotfaceVileGasWaitUntil;
    auto it = waitMap.find(bot->GetGUID());
    if (it != waitMap.end() && now < it->second)
        return true;

    return false;
}

//PP

bool IccPutricideGrowingOozePuddleTrigger::IsActive()
{
    // Early return if boss doesn't exist
    Unit* boss = AI_VALUE2(Unit*, "find target", "professor putricide");
    if (!boss)
        return false;

    GuidVector const& npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    for (auto const& npc : npcs)
    {
        if (Unit* unit = botAI->GetUnit(npc))
        {
            const uint32 entry = unit->GetEntry();
            if (entry == NPC_GROWING_OOZE_PUDDLE)
                return true;
        }
    }

    return false;
}

bool IccPutricideVolatileOozeTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "volatile ooze");
    if (!boss)
        return false;

    if (botAI->HasAura("Gaseous Bloat", bot))
        return false;

    return true;
}

bool IccPutricideGasCloudTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "gas cloud");
    if (!boss)
        return false;

    Unit* boss1 = AI_VALUE2(Unit*, "find target", "volatile ooze");

    bool hasGaseousBloat = botAI->HasAura("Gaseous Bloat", bot);

    if (hasGaseousBloat && boss1)
        return true;

    if (boss1)
        return false;

    return true;
}

bool IccPutricideMutatedPlagueTrigger::IsActive()
{
    return AI_VALUE2(Unit*, "find target", "professor putricide") != nullptr;
}

bool IccPutricideMalleableGooTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "professor putricide");
    if (!boss)
        return false;

    Difficulty const diff = bot->GetRaidDifficulty();

    // Heroic cheat buffs — apply to all group members (bots + real players)
    if (boss && boss->IsInCombat() && sPlayerbotAIConfig.EnableICCBuffs &&
        (diff == RAID_DIFFICULTY_10MAN_HEROIC || diff == RAID_DIFFICULTY_25MAN_HEROIC))
    {
        if (Group* buffGroup = bot->GetGroup())
        {
            for (GroupReference* itr = buffGroup->GetFirstMember(); itr; itr = itr->next())
            {
                Player* member = itr->GetSource();
                if (!member || !member->IsAlive() || !member->IsInWorld())
                    continue;

                IccApplyHeroicBuffToMember(member, false, true);

                if (PlayerbotAI::IsTank(member) && !member->HasAura(SPELL_SPITEFULL_FURY) &&
                    boss->GetVictim() != member)
                    member->AddAura(SPELL_SPITEFULL_FURY, member);
            }
        }
    }

    return true;
}

bool IccPutricideAbominationTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "professor putricide");
    if (!boss)
        return false;

    if (!PlayerbotAI::IsAssistTank(bot))
        return false;

    // Already piloting - keep action firing until vehicle drops.
    if (Unit* veh = bot->GetVehicleBase())
    {
        uint32 e = veh->GetEntry();
        if (e == NPC_MUTATED_ABOMINATION_10 || e == NPC_MUTATED_ABOMINATION_25)
            return true;
    }

    // Phase 3: boss takes toy back. No transformation.
    if (boss->HealthBelowPct(35))
        return false;

    // Someone else already piloting - do not drink.
    if (Group* group = bot->GetGroup())
    {
        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
        {
            Player* m = itr->GetSource();
            if (!m || m == bot || !m->IsAlive())
                continue;
            if (Unit* vb = m->GetVehicleBase())
            {
                uint32 e = vb->GetEntry();
                if (e == NPC_MUTATED_ABOMINATION_10 || e == NPC_MUTATED_ABOMINATION_25)
                    return false;
            }
        }
    }

    // Require at least one Growing Ooze Puddle nearby.
    GuidVector const npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    for (auto const& g : npcs)
    {
        if (Unit* u = botAI->GetUnit(g))
            if (u->GetEntry() == NPC_GROWING_OOZE_PUDDLE)
                return true;
    }

    return false;
}

//BPC
// Diagnostics only (#398): changes no behaviour. Grep "[BPC398]" in Playerbots.log.
// "Bots pull mobs from behind the door during the Blood Prince Council": while a prince is present, writes one
// line the first time a bot has an ordinary (not summoned) creature as its victim ("atk") and one line the first
// time an ordinary creature shows up in a bot's attackers list ("seen"): who, which creature and where, how far
// from the bot and from the hall centre, line of sight, whether the creature already fights the bot or someone
// else, the bot's threat on it and the tail of the bot's own action history (which action did it).
// Summoned creatures (bombs, balls, nuclei, vortices, pets) and the three princes are skipped.
// The dedupe sets are shared by all raid instances, so they are guarded by a mutex.
static void IccBpcStrayDiag(Player* bot, PlayerbotAI* botAI)
{
    static std::mutex mtx;
    static std::unordered_set<uint64> seenVictim;
    static std::unordered_set<uint64> seenAttacker;

    auto isStray = [](Unit* unit) -> Creature*
    {
        Creature* c = unit ? unit->ToCreature() : nullptr;
        if (!c || c->IsSummon() || c->IsPet() || c->IsTotem() || c->IsGuardian())
            return nullptr;

        uint32 const entry = c->GetEntry();
        if (entry == NPC_PRINCE_KELESETH || entry == NPC_PRINCE_TALDARAM || entry == NPC_PRINCE_VALANAR)
            return nullptr;

        return c;
    };

    auto report = [&](char const* kind, Creature* c)
    {
        Unit* mobVictim = c->GetVictim();
        std::string last;
        if (Engine* engine = botAI->GetCurrentEngine())
        {
            last = engine->GetLastAction();
            if (last.size() > 150)
                last = last.substr(last.size() - 150);
        }

        LOG_INFO("playerbots",
                 "[BPC398] {} bot {} class {} -> {} {} at {:.0f},{:.0f},{:.0f} bot_dist {:.1f} "
                 "bot_at {:.0f},{:.0f},{:.0f} center_dist {:.1f} los {} mob_in_combat {} mob_victim {} "
                 "bot_threat {:.0f} last {}",
                 kind, bot->GetName(), uint32(bot->getClass()), c->GetEntry(), c->GetName(), c->GetPositionX(),
                 c->GetPositionY(), c->GetPositionZ(), bot->GetExactDist(c), bot->GetPositionX(), bot->GetPositionY(),
                 bot->GetPositionZ(), c->GetExactDist2d(ICC_BPC_CENTER_POSITION),
                 bot->IsWithinLOSInMap(c) ? 1 : 0, c->IsInCombat() ? 1 : 0,
                 mobVictim ? mobVictim->GetName() : std::string("none"), c->GetThreatMgr().GetThreat(bot), last);
    };

    std::lock_guard<std::mutex> guard(mtx);
    if (seenVictim.size() > 4000)
        seenVictim.clear();
    if (seenAttacker.size() > 4000)
        seenAttacker.clear();

    if (Creature* victim = isStray(bot->GetVictim()))
    {
        if (seenVictim.insert(victim->GetGUID().GetRawValue()).second)
            report("atk", victim);
    }

    auto* context = botAI->GetAiObjectContext();
    GuidVector const attackers = AI_VALUE(GuidVector, "attackers");
    for (ObjectGuid const& guid : attackers)
    {
        if (Creature* c = isStray(botAI->GetUnit(guid)))
        {
            if (seenAttacker.insert(c->GetGUID().GetRawValue()).second)
                report("seen", c);
        }
    }
}

bool IccBpcKelesethTankTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "prince keleseth");
    if (!boss)
        return false;

    IccStripExperienced(bot);

    if (!PlayerbotAI::IsAssistTank(bot))
        return false;

    Aura* aura = botAI->GetAura("Shadow Prison", bot, false, true);
    if (aura)
        if (aura->GetStackAmount() > 18)
            return false;

    return true;
}

// #398: the navmesh does not know door objects, so a bot that moves on its own walks through a closed Crimson Hall
// door and pulls the corridor behind it (02.01 05:16, a shaman stood at y 2703 south of the door at y 2710, three
// Darkfallen fought it). Hall bounds are the ones of spell_blood_council_summon_shadow_resonance in the core.
// Works only once a prince fights, so the bots waiting at the entrance before the pull are not touched.
bool IccBpcLeaveHallTrigger::IsActive()
{
    if (!bot->IsAlive())
        return false;

    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    if (x > 4585.0f && y > 2716.0f && y < 2822.0f)
        return false;

    if (bot->GetExactDist2d(ICC_BPC_CENTER_POSITION) > 120.0f)
        return false;

    for (char const* name : {"prince valanar", "prince taldaram", "prince keleseth"})
    {
        Unit* prince = AI_VALUE2(Unit*, "find target", name);
        if (prince && prince->IsAlive() && prince->IsInCombat())
            return true;
    }

    return false;
}

bool IccBpcMainTankTrigger::IsActive()
{
    if (!PlayerbotAI::IsTank(bot))
        return false;

    if (!IccAnyBloodPrincePresent(botAI))
        return false;

    IccBpcStrayDiag(bot, botAI);

    IccStripExperienced(bot);

    return true;
}

bool IccBpcEmpoweredVortexTrigger::IsActive()
{
    // Tanks should ignore this mechanic
    if (PlayerbotAI::IsMainTank(bot) || PlayerbotAI::IsAssistTank(bot))
        return false;

    Unit* valanar = AI_VALUE2(Unit*, "find target", "prince valanar");
    if (!valanar)
        return false;

    Aura* auraValanar = botAI->GetAura("Invocation of Blood", valanar);
    if (!auraValanar)
        return false;

    // Shadow Prison (heroic) hurts per second of movement and stacks. Over 12 stacks the tactic is off (upstream).
    // In 25 melee bots go out to their places once per phase and then stand (#402), so they may go up to 18 stacks
    // (as bomb-assigned bots do); staying at the boss for the cast costs more than the run.
    if (Aura* aura = botAI->GetAura("Shadow Prison", bot, false, true))
    {
        bool const melee25 = bot->GetMap()->Is25ManRaid() && !PlayerbotAI::IsTank(bot) &&
                             !PlayerbotAI::IsRanged(bot) && !PlayerbotAI::IsHeal(bot);
        uint8 const limit = melee25 ? 18 : 12;
        if (aura->GetStackAmount() > limit)
        {
            auto& timers = IcecrownHelpers::IccState(bot->GetInstanceId()).bpcPrisonLogTimers;
            uint32 const now = getMSTime();
            auto it = timers.find(bot->GetGUID());
            if (it == timers.end() || getMSTimeDiff(it->second, now) >= 10000)
            {
                timers[bot->GetGUID()] = now;
                LOG_INFO("playerbots", "[BPC402C] {} shadow prison {} stacks, vortex tactic off{}", bot->GetName(),
                         aura->GetStackAmount(), melee25 ? " (melee)" : "");
            }
            return false;
        }
    }

    return true;
}

bool IccBpcKineticBombTrigger::IsActive()
{
    if (!IccAnyBloodPrincePresent(botAI))
        return false;

    if (!PlayerbotAI::IsRanged(bot) || PlayerbotAI::IsHeal(bot))
        return false;

    // Allow up to 18 stacks for bomb-assigned bots (multiplier handles assignment)
    if (Aura* aura = botAI->GetAura("Shadow Prison", bot, false, true))
    {
        if (aura->GetStackAmount() > 18)
            return false;
    }

    static const std::array<uint32, 4> bombEntries = {NPC_KINETIC_BOMB1, NPC_KINETIC_BOMB2, NPC_KINETIC_BOMB3,
                                                      NPC_KINETIC_BOMB4};
    const GuidVector bombs = AI_VALUE(GuidVector, "possible targets no los");

    bool bombFound = false;

    for (const auto entry : bombEntries)
    {
        for (auto const& guid : bombs)
        {
            if (Unit* unit = botAI->GetUnit(guid))
            {
                if (unit->GetEntry() == entry)
                {
                    // Check if bomb is within valid Z-axis range
                    if (unit->GetPositionZ() - bot->GetPositionZ() < 35.0f)
                    {
                        bombFound = true;
                        break;
                    }
                }
            }
        }
        if (bombFound)
            break;
    }

    return PlayerbotAI::IsRangedDps(bot) && bombFound;
}

Unit* IccBpcBallOfFlameVictim(Unit* searcher, Unit** ball)
{
    if (ball)
        *ball = nullptr;

    if (!searcher)
        return nullptr;

    // Ball of Inferno Flame first: it is the one that hurts most and is handled specially
    for (uint32 const entry : {uint32(NPC_BALL_OF_INFERNO_FLAME), uint32(NPC_BALL_OF_FLAME)})
    {
        std::list<Creature*> balls;
        searcher->GetCreatureListWithEntryInGrid(balls, entry, 100.0f);
        for (Creature* flame : balls)
        {
            if (!flame || !flame->IsAlive())
                continue;

            Unit* victim = flame->GetVictim();
            if (!victim || !victim->IsAlive())
                continue;

            if (ball)
                *ball = flame;
            return victim;
        }
    }

    return nullptr;
}

bool IccBpcIsBallOfFlameVictim(Unit* searcher, Unit* member)
{
    if (!searcher || !member)
        return false;

    for (uint32 const entry : {uint32(NPC_BALL_OF_INFERNO_FLAME), uint32(NPC_BALL_OF_FLAME)})
    {
        std::list<Creature*> balls;
        searcher->GetCreatureListWithEntryInGrid(balls, entry, 100.0f);
        for (Creature* flame : balls)
            if (flame && flame->IsAlive() && flame->GetVictim() == member)
                return true;
    }

    return false;
}

// One ranged damage bot per Kinetic Bomb, the lowest bomb first. A hunter used to get the bomb wherever he stood
// and ran after it across the room, and a bot with more than 18 Shadow Prison stacks (its trigger is off) still
// got it, so nobody shot it (#367). Now: the bot that already targets the bomb keeps it, then the bots that reach
// it without walking (hunters first among them), then the nearest one.
Unit* IccBpcAssignedKineticBomb(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    if (!PlayerbotAI::IsRangedDps(bot))
        return nullptr;

    static float const MAX_HEIGHT_DIFF = 35.0f;
    static float const MAX_ASSIGN_RANGE = 80.0f;
    static float const KEEP_EXTRA_RANGE = 10.0f;
    static uint8 const MAX_PRISON_STACKS = 18;

    AiObjectContext* context = botAI->GetAiObjectContext();
    std::vector<Unit*> bombs;
    for (ObjectGuid const guid : AI_VALUE(GuidVector, "possible targets no los"))
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;

        uint32 const entry = unit->GetEntry();
        if (entry != NPC_KINETIC_BOMB1 && entry != NPC_KINETIC_BOMB2 && entry != NPC_KINETIC_BOMB3 &&
            entry != NPC_KINETIC_BOMB4)
            continue;

        if (unit->GetPositionZ() - ICC_BPC_CENTER_POSITION.GetPositionZ() > MAX_HEIGHT_DIFF)
            continue;

        bombs.push_back(unit);
    }

    if (bombs.empty())
        return nullptr;

    std::sort(bombs.begin(), bombs.end(),
              [](Unit* a, Unit* b) { return a->GetPositionZ() < b->GetPositionZ(); });

    // alive ranged damage bots; a bot chased by a Ball of Flame leads it away instead
    std::vector<Player*> shooters;
    auto const addShooter = [&](Player* member)
    {
        if (!member || !member->IsAlive() || member->GetMapId() != bot->GetMapId() || !GET_PLAYERBOT_AI(member) ||
            !PlayerbotAI::IsRangedDps(member) || IccBpcIsBallOfFlameVictim(bot, member))
            return;

        Aura* aura = botAI->GetAura("Shadow Prison", member, false, true);
        if (aura && aura->GetStackAmount() > MAX_PRISON_STACKS)
            return;

        shooters.push_back(member);
    };

    if (Group* group = bot->GetGroup())
    {
        for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
            addShooter(itr->GetSource());
    }
    else
        addShooter(bot);

    float const shootRange = sPlayerbotAIConfig.SpellDistance;
    for (Unit* bomb : bombs)
    {
        size_t best = shooters.size();
        uint32 bestTier = 0;
        float bestDist = 0.0f;
        for (size_t i = 0; i < shooters.size(); ++i)
        {
            float const dist = shooters[i]->GetExactDist2d(bomb);
            if (dist >= MAX_ASSIGN_RANGE)
                continue;

            uint32 tier = 3;
            if (shooters[i]->GetTarget() == bomb->GetGUID() && dist <= shootRange + KEEP_EXTRA_RANGE)
                tier = 0;
            else if (dist <= shootRange)
                tier = shooters[i]->getClass() == CLASS_HUNTER ? 1 : 2;

            if (best == shooters.size() || tier < bestTier || (tier == bestTier && dist < bestDist))
            {
                best = i;
                bestTier = tier;
                bestDist = dist;
            }
        }

        if (best == shooters.size())
            continue;

        if (shooters[best] == bot)
            return bomb;

        shooters.erase(shooters.begin() + best);
    }

    return nullptr;
}

bool IccBpcBallOfFlameTrigger::IsActive()
{
    if (PlayerbotAI::IsTank(bot))
        return false;

    if (!IccAnyBloodPrincePresent(botAI))
        return false;

    IccBpcStrayDiag(bot, botAI);

    // Any Ball of Flame or Ball of Inferno Flame that chases someone. This used to wait for Taldaram's
    // Invocation of Blood, but he conjures the plain Ball of Flame while NOT empowered, so for about two
    // thirds of the fight the chased bot (whose other actions the multiplier blocks) just stood in the
    // raid until the ball exploded on it.
    return IccBpcBallOfFlameVictim(bot) != nullptr;
}

// BQL

// Diagnostics only (#357): changes no behaviour. Grep "[BQL357]" in Playerbots.log.
// One line per tank bot per second while Lana'thel is in combat. The player report: the main tank pulls, steps
// back toward the tank spot and stands 2-5 s, and runs to the second tank only when the second tank reaches the
// throne. The line shows who is main/assist, who has the boss, where the bot's own movement is heading (spline
// end, last "MoveTo" point with its priority/age/delay) and the distances to the tank spot, the boss and the
// other tank, so that the "two movers fight" guess can be checked against real numbers.
static void IccBqlTankDiag(Player* bot, PlayerbotAI* botAI, Unit* boss, AiObjectContext* context)
{
    if (!PlayerbotAI::IsTank(bot) || !bot->IsAlive() || !boss->IsAlive() || !boss->IsInCombat())
        return;

    static std::mutex lock;
    static std::unordered_map<uint64, uint32> lastLog;
    uint32 const now = getMSTime();
    {
        std::lock_guard<std::mutex> guard(lock);
        uint32& last = lastLog[bot->GetGUID().GetRawValue()];
        if (last && now - last < 1000)
            return;
        last = now;
    }

    Player* other = nullptr;
    if (Group* group = bot->GetGroup())
    {
        for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* member = itr->GetSource();
            if (member && member != bot && member->IsAlive() && PlayerbotAI::IsTank(member))
            {
                other = member;
                break;
            }
        }
    }

    Unit* mainTank = context->GetValue<Unit*>("main tank")->Get();
    Unit* victim = boss->GetVictim();
    Unit* target = context->GetValue<Unit*>("current target")->Get();

    bool const splineActive = !bot->movespline->Finalized();
    G3D::Vector3 const end = splineActive ? bot->movespline->FinalDestination() : G3D::Vector3(0.0f, 0.0f, 0.0f);
    Position const endPos(end.x, end.y, end.z);
    float const endToSpot = splineActive ? endPos.GetExactDist2d(ICC_BQL_TANK_POSITION) : -1.0f;
    float const endToOther = (splineActive && other) ? endPos.GetExactDist2d(other) : -1.0f;
    float const endToBoss = splineActive ? endPos.GetExactDist2d(boss) : -1.0f;

    LastMovement& lm = context->GetValue<LastMovement&>("last movement")->Get();
    uint32 const lmAge = lm.msTime ? now - lm.msTime : 0;

    LOG_INFO("playerbots",
             "[BQL357] instance={} bot={} main={} assist={} aggro={} victim={} mtank={} target={} other={} "
             "dOther={:.1f} dSpot={:.1f} dBoss={:.1f} bossSpot={:.1f} bossHp={:.0f} mirror={} moving={} spline={} "
             "end=({:.1f},{:.1f}) endSpot={:.1f} endOther={:.1f} endBoss={:.1f} lm=({:.1f},{:.1f}) lmPrio={} "
             "lmAge={} lmDelay={:.0f} boss=({:.1f},{:.1f},{:.1f}) me=({:.1f},{:.1f})",
             bot->GetInstanceId(), bot->GetName(), PlayerbotAI::IsMainTank(bot) ? 1 : 0,
             PlayerbotAI::IsAssistTank(bot) ? 1 : 0, botAI->HasAggro(boss) ? 1 : 0,
             victim ? victim->GetName() : "-", mainTank ? mainTank->GetName() : "-",
             target ? target->GetName() : "-", other ? other->GetName() : "-",
             other ? bot->GetExactDist2d(other) : -1.0f, bot->GetExactDist2d(ICC_BQL_TANK_POSITION),
             bot->GetExactDist2d(boss), boss->GetExactDist2d(ICC_BQL_TANK_POSITION), boss->GetHealthPct(),
             botAI->GetAura("Blood Mirror", bot) ? 1 : 0, bot->isMoving() ? 1 : 0, splineActive ? 1 : 0, end.x, end.y,
             endToSpot, endToOther, endToBoss, lm.lastMoveToX, lm.lastMoveToY, static_cast<uint32>(lm.priority),
             lmAge, lm.lastdelayTime, boss->GetPositionX(), boss->GetPositionY(), boss->GetPositionZ(),
             bot->GetPositionX(), bot->GetPositionY());
}

bool IccBqlGroupPositionTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "blood-queen lana'thel");
    if (!boss)
        return false;

    if (IccAnyBloodPrincePresent(botAI))
        return false;

    IccStripExperienced(bot);
    IccBqlTankDiag(bot, botAI, boss, context);

    return true;
}

bool IccBqlPactOfDarkfallenTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "blood-queen lana'thel");
    if (!boss)
        return false;

    if (IccAnyBloodPrincePresent(botAI))
        return false;

    Aura* aura = botAI->GetAura("Pact of the Darkfallen", bot);
    if (!aura)
        return false;

    return true;
}

bool IccBqlVampiricBiteTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "blood-queen lana'thel");
    if (!boss)
        return false;

    if (IccAnyBloodPrincePresent(botAI))
        return false;

    Aura* aura = botAI->GetAura("Frenzied Bloodthirst", bot);
    if (!aura)
        return false;

    return true;
}

// Sister Svalna
bool IccValkyreSpearTrigger::IsActive()
{
    // Check if there's a spear nearby
    if (bot->FindNearestCreature(NPC_SPEAR, 30.0f))
        return true;

    return false;
}

bool IccSisterSvalnaTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sister svalna");
    if (!boss)
        return false;

    if (bot->GetExactDist2d(boss) > 30.0f)
        return false;

    return true;
}

// VDW
bool IccValithriaGroupTrigger::IsActive()
{
    Unit* boss = bot->FindNearestCreature(NPC_VALITHRIA_DREAMWALKER, 60.0f);
    if (!boss)
        return false;

    IccStripExperienced(bot);

    return true;
}

bool IccValithriaZombieKiteTrigger::IsActive()
{
    Unit* boss = bot->FindNearestCreature(NPC_VALITHRIA_DREAMWALKER, 60.0f);
    if (!boss)
        return false;

    if (PlayerbotAI::IsTank(bot))
        return false;

    std::list<Creature*> zombies;
    bot->GetCreatureListWithEntryInGrid(zombies, NPC_BLISTERING_ZOMBIE, 60.0f);
    for (Creature* z : zombies)
    {
        if (z && z->IsAlive() && z->GetVictim() == bot)
            return true;
    }

    return false;
}

bool IccValithriaPortalTrigger::IsActive()
{
    Unit* boss = bot->FindNearestCreature(NPC_VALITHRIA_DREAMWALKER, 60.0f);
    if (!boss)
        return false;

    Aura* aura = botAI->GetAura("Twisted Nightmares", bot, false, true);
    if (aura && aura->GetStackAmount() >= 25)
        return false;

    // Only healers should use portals
    if (!PlayerbotAI::IsHeal(bot) || bot->HasAura(SPELL_DREAM_STATE))
        return false;

    Creature* worm = bot->FindNearestCreature(NPC_ROT_WORM, 60.0f);
    Creature* zombie = bot->FindNearestCreature(NPC_BLISTERING_ZOMBIE, 60.0f);

    if ((worm && worm->GetVictim() == bot) || (zombie && zombie->GetVictim() == bot))
        return false;

    auto const shouldHealRaid = IccValithriaShouldHealRaid(bot);
    if (!shouldHealRaid.has_value() || *shouldHealRaid)
        return false;

    // Find the nearest portal creature
    Creature* portal1 = bot->FindNearestCreature(NPC_DREAM_PORTAL, 60.0f);
    if (!portal1)
        portal1 = bot->FindNearestCreature(NPC_DREAM_PORTAL_PRE_EFFECT, 60.0f);

    Creature* portal2 = bot->FindNearestCreature(NPC_NIGHTMARE_PORTAL, 60.0f);
    if (!portal2)
        portal2 = bot->FindNearestCreature(NPC_NIGHTMARE_PORTAL_PRE_EFFECT, 60.0f);

    return portal1 || portal2;
}

bool IccValithriaHealTrigger::IsActive()
{
    Unit* boss = bot->FindNearestCreature(NPC_VALITHRIA_DREAMWALKER, 60.0f);
    if (!boss)
        return false;

    // Only healers should use healing
    if (!PlayerbotAI::IsHeal(bot) || bot->HasAura(SPELL_DREAM_STATE) || bot->HealthBelowPct(50))
        return false;

    Creature* worm = bot->FindNearestCreature(NPC_ROT_WORM, 60.0f);
    Creature* zombie = bot->FindNearestCreature(NPC_BLISTERING_ZOMBIE, 60.0f);

    if ((worm && worm->GetVictim() == bot) || (zombie && zombie->GetVictim() == bot))
        return false;

    auto const shouldHealRaid = IccValithriaShouldHealRaid(bot);
    if (!shouldHealRaid.has_value() || *shouldHealRaid)
        return false;

    if (bot->GetHealthPct() < 50.0f)
        return false;

    // For Valithria healers, check portal logic
    // If no portal is found within 100 yards, we should heal
    if (!bot->FindNearestCreature(NPC_DREAM_PORTAL, 60.0f) && !bot->FindNearestCreature(NPC_NIGHTMARE_PORTAL, 60.0f))
        return true;

    if (bot->FindNearestCreature(NPC_DREAM_PORTAL, 10.0f) || bot->FindNearestCreature(NPC_NIGHTMARE_PORTAL, 10.0f))
        return false;

    // If portal is far but within 100 yards, heal while moving to it
    return true;
}

bool IccValithriaDreamCloudTrigger::IsActive()
{
    if (!bot->HasAura(SPELL_DREAM_STATE) || bot->HealthBelowPct(50))
        return false;

    return true;
}

//SINDRAGOSA
bool IccSindragosaGroupPositionTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
    {
        // #297: the tank auras below (1% threat, magic barrier) are permanent (duration -1) and are only
        // removed while this trigger sees the boss. If Sindragosa dies (or the bot drops off her threat list)
        // with the aura up, it stays forever: the assist tank then never holds threat on later trash.
        // Only a tank that has one of the two auras pays for the creature search.
        if (PlayerbotAI::IsTank(bot) && (bot->HasAura(SPELL_NO_THREAT) || bot->HasAura(SPELL_MAGIC_BARRIER)) &&
            !bot->FindNearestCreature(NPC_SINDRAGOSA, 400.0f, true))
        {
            bot->RemoveAura(SPELL_NO_THREAT);
            bot->RemoveAura(SPELL_MAGIC_BARRIER);
        }
        return false;
    }

    // Throttle expensive per-bot work (group iteration + tomb search) to once per second.
    // These are side-effects that must run even when the trigger returns false.
    uint32 const now = getMSTime();
    if (getMSTimeDiff(_lastPeriodicMs, now) >= 1000)
    {
        _lastPeriodicMs = now;

        Difficulty diff = bot->GetRaidDifficulty();

        if (sPlayerbotAIConfig.EnableICCBuffs && boss->IsInCombat() && diff &&
            (diff == RAID_DIFFICULTY_10MAN_HEROIC || diff == RAID_DIFFICULTY_25MAN_HEROIC))
        {
            //-------CHEAT-------
            // Apply to every alive group member so real players benefit too,
            if (Group* group = bot->GetGroup())
            {
                for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
                {
                    Player* member = itr->GetSource();
                    if (!member || !member->IsAlive() || !member->IsInWorld())
                        continue;

                    IccApplyHeroicBuffToMember(member, false, true);

                    if (botAI->IsMainTank(member) && boss->GetVictim() != member &&
                        !member->HasAura(SPELL_SPITEFULL_FURY))
                        member->AddAura(SPELL_SPITEFULL_FURY, member);
                }
            }
            //-------CHEAT-------
        }

        if (botAI->IsTank(bot))
        {
            // Strip Mystic Buffet: the cheat that makes single-tanking P3 survivable.
            if (Aura* aura = botAI->GetAura("mystic buffet", bot, false, false))
                bot->RemoveAura(aura->GetId());

            // Shield tanks while a tomb is up, Blistering Cold is casting, or a last
            // phase beacon is out (tomb about to form, healers already scattering).
            bool const shield = (boss->HasUnitState(UNIT_STATE_CASTING) && IccBossCastingBlisteringCold(boss)) ||
                                (boss->HealthBelowPct(35) && IccAnyGroupMemberHasAura(bot, SPELL_FROST_BEACON)) ||
                                !IccGetCreaturesByEntries(bot, {NPC_TOMB1, NPC_TOMB2, NPC_TOMB3, NPC_TOMB4}, 150.0f).empty();
            if (shield && !bot->HasAura(SPELL_MAGIC_BARRIER))
                bot->AddAura(SPELL_MAGIC_BARRIER, bot);
            else if (!shield && bot->HasAura(SPELL_MAGIC_BARRIER))
                bot->RemoveAura(SPELL_MAGIC_BARRIER);

            // Assist tanks generate no threat while another main tank is alive, so
            // they can never win the threat race at the pull; dropped on promotion.
            bool mtAlive = false;
            if (Group* group = bot->GetGroup())
            {
                for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
                {
                    Player* member = itr->GetSource();
                    if (member && member != bot && member->IsAlive() && botAI->IsMainTank(member))
                    {
                        mtAlive = true;
                        break;
                    }
                }
            }

            if (mtAlive && !botAI->IsMainTank(bot))
            {
                if (!bot->HasAura(SPELL_NO_THREAT))
                    bot->AddAura(SPELL_NO_THREAT, bot);
            }
            else if (bot->HasAura(SPELL_NO_THREAT))
                bot->RemoveAura(SPELL_NO_THREAT);
        }
    }

    // Air phase: give all tanks nitro boosts so they can quickly reposition to tombs
    if (boss->IsInCombat() && PlayerbotAI::IsTank(bot) &&
        boss->GetExactDist2d(ICC_SINDRAGOSA_FLYING_POSITION.GetPositionX(), ICC_SINDRAGOSA_FLYING_POSITION.GetPositionY()) < 50.0f)
    {
        if (!bot->HasAura(SPELL_NITRO_BOOSTS))
            bot->AddAura(SPELL_NITRO_BOOSTS, bot);
    }

    // Last phase: the main tank must keep tanking, never run to a tomb spot.
    // Strip its Frost Beacon so the tomb-positioning logic doesn't apply. The
    // assist tank keeps its beacon and is allowed to move to the beacon spot.
    if (PlayerbotAI::IsMainTank(bot) && bot->HasAura(SPELL_FROST_BEACON) && boss->HealthBelowPct(35) &&
        boss->GetExactDist2d(ICC_SINDRAGOSA_FLYING_POSITION.GetPositionX(), ICC_SINDRAGOSA_FLYING_POSITION.GetPositionY()) >= 30.0f)
        bot->RemoveAura(SPELL_FROST_BEACON);

    if (!boss || bot->HasAura(SPELL_FROST_BEACON) || boss->GetExactDist2d(ICC_SINDRAGOSA_FLYING_POSITION.GetPositionX(), ICC_SINDRAGOSA_FLYING_POSITION.GetPositionY()) < 50.0f)
        return false;

    return true;
}

bool IccSindragosaFrostBeaconTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
        return false;

    Group* group = bot->GetGroup();
    if (!group)
        return false;

    if (bot->HasAura(SPELL_FROST_BEACON))
        return true;

    Group::MemberSlotList const& groupSlot = group->GetMemberSlots();
    for (Group::member_citerator itr = groupSlot.begin(); itr != groupSlot.end(); ++itr)
    {
        Player* member = ObjectAccessor::FindPlayer(itr->guid);
        if (!member || !member->IsAlive())
            continue;

        if (member->HasAura(SPELL_FROST_BEACON))  // If any player has Frost Beacon, keep trigger active
            return true;
    }

    return false;
}

bool IccSindragosaHotTrigger::IsActive()
{
    if (!PlayerbotAI::IsHeal(bot))
        return false;

    if (bot->HasAura(SPELL_FROST_BEACON))
        return false;

    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
        return false;

    return IccAnyGroupMemberHasAura(bot, SPELL_FROST_BEACON);
}

bool IccSindragosaBlisteringColdTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
        return false;

    if (PlayerbotAI::IsTank(bot))
        return false;

    // Don't move if any bot in group has ice tomb
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    float dist = bot->GetExactDist2d(boss->GetPositionX(), boss->GetPositionY());

    if (dist >= 33.0f)
        return false;

    bool isCasting = false;
    if (boss && boss->HasUnitState(UNIT_STATE_CASTING))
        isCasting = true;

    bool isBlisteringCold = IccBossCastingBlisteringCold(boss);

    return isCasting && isBlisteringCold;
}

bool IccSindragosaUnchainedMagicTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
        return false;

    Aura* aura = botAI->GetAura("unchained magic", bot, false, false);
    if (!aura)
        return false;

    bool isBlisteringCold = IccBossCastingBlisteringCold(boss);

    if (boss && boss->HasUnitState(UNIT_STATE_CASTING) && isBlisteringCold)
        return false;

    return true;
}

bool IccSindragosaChilledToTheBoneTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
        return false;

    Aura* aura = botAI->GetAura("Chilled to the Bone", bot, false, false);
    if (!aura)
        return false;

    bool isBlisteringCold = IccBossCastingBlisteringCold(boss);

    if (boss && boss->HasUnitState(UNIT_STATE_CASTING) && isBlisteringCold)
        return false;

    return true;
}

bool IccSindragosaMysticBuffetTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
        return false;

    if (PlayerbotAI::IsTank(bot))
        return false;

    if (boss->GetVictim() == bot)
        return false;

    // Last phase only. Do not gate on the bot's own Mystic Buffet aura:
    // hiding sheds it, so aura-less bots must still run the action or nobody
    // is left to mark and kill the tomb once the raid has shed its stacks.
    if (!boss->HealthBelowPct(35))
        return false;

    if (bot->HasAura(SPELL_FROST_BEACON))
        return false;

    // Blistering Cold takes priority over tomb-hiding in the last phase:
    // skip hiding so the bot can run to the safe spot instead.
    if (boss->HasUnitState(UNIT_STATE_CASTING) && IccBossCastingBlisteringCold(boss))
        return false;

    return true;
}

bool IccSindragosaFrostBombTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "sindragosa");
    if (!boss)
        return false;

    if (!bot->IsAlive())  // Skip if dead
        return false;

    // Tombed bots intentionally pass through: the action pins their group to
    // the current tomb's zone so when freed they don't migrate to the wrong
    // zone. The action returns false for tombed bots without moving them.
    if (boss->GetExactDist2d(ICC_SINDRAGOSA_FLYING_POSITION.GetPositionX(), ICC_SINDRAGOSA_FLYING_POSITION.GetPositionY()) < 50.0f && !boss->HealthBelowPct(25) && !boss->HealthAbovePct(99))
        return true;

    return false;
}

//LK

bool IccLichKingShadowTrapTrigger::IsActive()
{
    Unit* boss = IccFindLichKing(botAI);
    if (!boss)
        return false;

    bool hasPlague = botAI->HasAura("Necrotic Plague", bot);
    if (hasPlague)
        return false;

    if (!PlayerbotAI::IsMainTank(bot))
        return false;

    if (boss->HealthBelowPct(65))
        return false;

    // search for all nearby traps
    GuidVector npcs = AI_VALUE(GuidVector, "nearest hostile npcs");
    std::vector<Unit*> nearbyTraps;

    for (auto& npc : npcs)
    {
        Unit* unit = botAI->GetUnit(npc);
        if (!unit || !unit->IsAlive())
            continue;

        if (unit->GetEntry() == NPC_SHADOW_TRAP && bot->GetExactDist2d(unit) < 11.0f)  // shadow trap
            return true;
    }

    return false;
}

bool IccLichKingNecroticPlagueTrigger::IsActive()
{
    if (!IccFindLichKing(botAI))
        return false;

    return botAI->HasAura("Necrotic Plague", bot);
}

bool IccLichKingWinterTrigger::IsActive()
{
    Unit* boss = IccFindLichKing(botAI);
    if (!boss)
        return false;

    return IccBossHasRemorselessWinter(boss);
}

bool IccLichKingAddsTrigger::IsActive()
{
    if (bot->HasAura(SPELL_HARVEST_SOUL_VALKYR))
        return false;

    if (botAI->HasAura("Necrotic Plague", bot))
        return false;

    if (bot->FindNearestCreature(NPC_TERENAS_MENETHIL_HC, 30.0f) ||
        bot->FindNearestCreature(NPC_TERENAS_MENETHIL, 30.0f))
        return true;

    if (!IccFindLichKing(botAI))
        return false;

    return true;
}

bool IccLichKingSpiritBombTrigger::IsActive()
{
    return IccLichKingSpiritBombAction::IsBombThreatActive(botAI, bot);
}
