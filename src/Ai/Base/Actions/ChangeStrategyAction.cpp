/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ChangeStrategyAction.h"
#include "Event.h"
#include "PlayerbotRepository.h"
#include "Playerbots.h"

// Helper function for prefixes used by combat and non-combat strategy commands.
static void HandleStrategyCommon(PlayerbotAI* botAI, std::string const& text, BotState state)
{
    std::vector<std::string> splitted = split(text, ',');
    for (std::vector<std::string>::iterator i = splitted.begin(); i != splitted.end(); i++)
    {
        char const* name = i->c_str();
        switch (name[0])
        {
            case '+':
            case '-':
            case '~':
                PlayerbotRepository::instance().Save(botAI);
                break;
            case '!':
                botAI->SelectiveResetStrategies(state);
                PlayerbotRepository::instance().Save(botAI);
                break;
            case '?':
                break;
        }
    }
}

bool ChangeCombatStrategyAction::Execute(Event event)
{
    std::string const text = event.getParam();
    botAI->ChangeStrategy(text.empty() ? getName() : text, BOT_STATE_COMBAT);
    if (event.GetSource() == "co")
        HandleStrategyCommon(botAI, text, BOT_STATE_COMBAT);

    return true;
}

bool ChangeNonCombatStrategyAction::Execute(Event event)
{
    std::string const text = event.getParam();

    uint32 account = bot->GetSession()->GetAccountId();
    Player* master = botAI->GetMaster();
    // Random bots of the world keep their loot strategy; a bot in the master's own guild (guild bot) obeys like an altbot
    bool const masterGuildBot = master && bot->GetGuildId() && bot->GetGuildId() == master->GetGuildId();
    if (sPlayerbotAIConfig.IsInRandomAccountList(account) && master && !master->CanBeGameMaster() && !masterGuildBot)
    {
        if (text.find("loot") != std::string::npos)
        {
            botAI->TellError("You can change any strategy except loot");
            return false;
        }
    }

    botAI->ChangeStrategy(text, BOT_STATE_NON_COMBAT);

    // Persist loot/gather preferences so they survive ResetStrategies()
    if (text.find("-loot") != std::string::npos)
        botAI->lootStrategyDisabled = true;
    if (text.find("+loot") != std::string::npos)
        botAI->lootStrategyDisabled = false;
    if (text.find("-gather") != std::string::npos)
        botAI->gatherStrategyDisabled = true;
    if (text.find("+gather") != std::string::npos)
        botAI->gatherStrategyDisabled = false;

    if (event.GetSource() == "nc")
        HandleStrategyCommon(botAI, text, BOT_STATE_NON_COMBAT);

    return true;
}

bool ChangeDeadStrategyAction::Execute(Event event)
{
    std::string const text = event.getParam();
    botAI->ChangeStrategy(text, BOT_STATE_DEAD);
    return true;
}
