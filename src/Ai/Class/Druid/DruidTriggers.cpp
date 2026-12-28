/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DruidTriggers.h"
#include "SpellHistory.h"
#include "DynamicObject.h"
#include "Engine.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "Player.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "TargetValue.h"

#include <mutex>
#include <unordered_map>

bool MarkOfTheWildTrigger::IsActive()
{
    return BuffTrigger::IsActive() && !botAI->HasAura("gift of the wild", GetTarget());
}

bool ThornsOnPartyTrigger::IsActive()
{
    return BuffOnPartyTrigger::IsActive() && !botAI->HasAura("thorns", GetTarget());
}

bool EntanglingRootsKiteTrigger::IsActive()
{
    return DebuffTrigger::IsActive() && AI_VALUE(uint8, "attacker count") < 3 && !GetTarget()->GetPower(POWER_MANA);
}

bool ThornsTrigger::IsActive() { return BuffTrigger::IsActive() && !botAI->HasAura("thorns", GetTarget()); }

namespace
{
// #297 diag: druid tank bots stay in caster form during raid fights and lose threat.
// Logs when the bear form is lost in raid combat, how long it stays missing and what the
// engine did with "dire bear form" meanwhile. Changes no behaviour. Grep "[DF297]" in Playerbots.log.
struct Df297State
{
    bool missing = false;
    uint32 since = 0;
    uint32 lastLog = 0;
};

std::mutex g_df297Lock;
std::unordered_map<ObjectGuid::LowType, Df297State> g_df297;

float Df297ManaPct(Player* bot)
{
    uint32 const maxMana = bot->GetMaxPower(POWER_MANA);
    return maxMana ? 100.0f * bot->GetPower(POWER_MANA) / maxMana : 0.0f;
}

std::string Df297Trail(PlayerbotAI* botAI)
{
    Engine* engine = botAI->GetCurrentEngine();
    if (!engine)
        return "-";
    std::string trail = engine->GetLastAction();
    if (trail.empty())
        return "-";
    if (trail.size() > 400)
        trail = trail.substr(trail.size() - 400);
    return trail;
}

void Df297Log(PlayerbotAI* botAI, Player* bot, bool noForm)
{
    if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->GetMap()->IsRaid())
        return;

    uint32 const now = getMSTime();
    bool const combat = bot->IsInCombat();

    std::lock_guard<std::mutex> guard(g_df297Lock);
    Df297State& st = g_df297[bot->GetGUID().GetCounter()];

    if (noForm && combat)
    {
        bool const first = !st.missing;
        if (first)
        {
            st.missing = true;
            st.since = now;
        }
        else if (getMSTimeDiff(st.lastLog, now) < 3000)
            return;
        st.lastLog = now;

        Unit* victim = bot->GetVictim();
        Spell* spell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        LOG_INFO("playerbots",
                 "[DF297] {} bot={} map={} inst={} for={}ms alive={} form={} vehicle={} hp={:.0f}% mana={:.0f}% "
                 "stun={} silence={} casting={} can_cast={} target={} trail={}",
                 first ? "lost" : "noform", bot->GetName(), bot->GetMapId(), bot->GetInstanceId(),
                 getMSTimeDiff(st.since, now), bot->IsAlive(), uint32(bot->GetShapeshiftForm()),
                 bot->GetVehicle() != nullptr, bot->GetHealthPct(), Df297ManaPct(bot),
                 bot->HasUnitState(UNIT_STATE_STUNNED), bot->HasUnitFlag(UNIT_FLAG_SILENCED),
                 spell ? spell->m_spellInfo->Id : 0, botAI->CanCastSpell("dire bear form", bot),
                 victim ? victim->GetName() : "-", Df297Trail(botAI));
    }
    else if (st.missing)
    {
        LOG_INFO("playerbots", "[DF297] back bot={} inst={} after={}ms form={} combat={} alive={}", bot->GetName(),
                 bot->GetInstanceId(), getMSTimeDiff(st.since, now), uint32(bot->GetShapeshiftForm()), combat,
                 bot->IsAlive());
        st.missing = false;
    }
}
}  // namespace

bool BearFormTrigger::IsActive()
{
    bool const noForm = !botAI->HasAnyAuraOf(bot, "bear form", "dire bear form", nullptr);
    Df297Log(botAI, bot, noForm);
    return noForm;
}

bool TreeFormTrigger::IsActive()
{
    return !bot->HasAura(SPELL_TREE_OF_LIFE);
}

bool CatFormTrigger::IsActive() { return !botAI->HasAura("cat form", bot); }

bool HealerShouldAttackAndNotBlanketingTrigger::IsActive()
{
    if (bot->GetGroup() && bot->HasSpell(SPELL_TREE_OF_LIFE) && botAI->HasStrategy("blanketing", BOT_STATE_COMBAT))
        return false;

    return HealerShouldAttackTrigger::IsActive();
}

Unit* BlanketHotTrigger::GetTarget() { return botAI->GetUnit(AI_VALUE2(ObjectGuid, "blanket hot target", _spell)); }

bool BlanketHotTrigger::IsActive()
{
    if (!bot->GetGroup() || !botAI->HasStrategy("resto", BOT_STATE_COMBAT))
        return false;

    return GetTarget();
}

bool AquaticFormTrigger::IsActive()
{
    return !bot->IsInCombat() && !botAI->HasAura("aquatic form", bot) &&
           bot->GetLiquidData().Status == LIQUID_MAP_UNDER_WATER;
}

bool ProwlTrigger::IsActive()
{
    if (botAI->HasAura("prowl", bot) || bot->IsInCombat())
        return false;

    if (!botAI->HasSpell("prowl"))
        return false;

    uint32 const prowlId = AI_VALUE2(uint32, "spell id", "prowl");
    if (bot->GetSpellHistory()->HasCooldown(prowlId))
        return false;

    float distance = 30.f;

    Unit* target = AI_VALUE(Unit*, "enemy player target");
    if (target && !target->IsInWorld())
        return false;
    if (!target)
        target = AI_VALUE(Unit*, "grind target");
    if (!target)
        target = AI_VALUE(Unit*, "dps target");
    if (!target)
        return false;

    if (target && target->GetVictim())
        distance -= 10;
    if (target->isMoving() && target->GetVictim())
        distance -= 10;
    if (bot->InBattleground())
        distance += 15;
    if (bot->InArena())
        distance += 15;

    return target && ServerFacade::instance().GetDistance2d(bot, target) < distance;
}

const std::set<uint32> HurricaneChannelCheckTrigger::HURRICANE_SPELL_IDS = {
    16914,  // Hurricane Rank 1
    17401,  // Hurricane Rank 2
    17402,  // Hurricane Rank 3
    27012,  // Hurricane Rank 4
    48467   // Hurricane Rank 5
};

bool HurricaneChannelCheckTrigger::IsActive()
{
    if (Spell* spell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
    {
        if (!HURRICANE_SPELL_IDS.count(spell->m_spellInfo->Id))
            return false;

        // Find this bot's own Hurricane DynamicObject
        DynamicObject* dynObj = nullptr;
        for (uint32 spellId : HURRICANE_SPELL_IDS)
        {
            dynObj = bot->GetDynObject(spellId);
            if (dynObj)
                break;
        }

        if (!dynObj)
            return false;

        // Count attackers actually inside the Hurricane AoE
        return !HasEnoughAoeTargets(botAI, dynObj->GetPosition(), dynObj->GetRadius(), minEnemies);
    }

    return false;
}
