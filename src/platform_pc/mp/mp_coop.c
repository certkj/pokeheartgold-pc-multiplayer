/*
 * mp_coop.c - see mp_coop.h.
 *
 * The battle type is TRAINER | DOUBLES | LINK | MULTI | FRONTIER, which the
 * game knows how to play: the owner's game runs the battle and the trainers,
 * both show it. That kind of battle gives nothing and leaves no trace, so
 * pc_mp_coop_battle_over and the reward task do what an ordinary trainer
 * battle does: HP, PP and status are kept, and on a victory each player gets
 * the prize money and the Exp. Points, with new levels, moves and evolutions.
 *
 * An ordinary trainer beaten together counts as beaten in both saves. Gym
 * leaders, rivals and other trainers with a script of their own only count in
 * the owner's: their story could not go on in the save of the friend.
 */
#include "global.h"

#include "constants/battle.h"
#include "constants/sndseq.h"
#include "constants/species.h"
#include "constants/std_script.h"
#include "constants/trainers.h"

#include "battle/battle.h"
#include "battle/battle_setup.h"
#include "battle/battle_system.h"

#include "bag.h"
#include "blackout.h"
#include "encounter.h"
#include "evolution_scene.h"
#include "field_overworld_restore.h"
#include "field_overworld_transition.h"
#include "field_system.h"
#include "game_stats.h"
#include "item.h"
#include "launch_application.h"
#include "map_header.h"
#include "party.h"
#include "player_data.h"
#include "pokedex.h"
#include "pokemon.h"
#include "pokemon_mood.h"
#include "pokemon_summary.h"
#include "pm_string.h"
#include "save_arrays.h"
#include "script.h"
#include "script_manager.h"
#include "script_pokemon_util.h"
#include "sound_playback.h"
#include "system.h"
#include "trainer_data.h"
#include "use_item_on_mon.h"

#include "mp_coop.h"
#include "mp_dialog.h"
#include "mp_link.h"
#include "platform_pc.h"

#include <string.h>

#define COOP_BATTLE_TYPE \
    (BATTLE_TYPE_TRAINER | BATTLE_TYPE_DOUBLES | BATTLE_TYPE_LINK | BATTLE_TYPE_MULTI | BATTLE_TYPE_FRONTIER)

/* battle_command.c */
u32  CalcPrizeMoney(BattleSystem *battleSystem, BattleContext *ctx, int trainerIndex);
void BattleScript_CalcEffortValues(Party *party, int partySlot, u32 species, u32 form);

/* What the friend's game must know of the battle (both are little endian). */
typedef struct {
    u16 trainer1, trainer2;       /* trainer2 0 or = trainer1: one trainer */
    u16 mapSection, mapNumber;
    u8  battleBg, terrain, timeOfDay, weather;
    u8  ordinary;                 /* counts as beaten in both saves */
    u8  harmless;                 /* losing is part of the story: no blackout */
} CoopInfo;

static CoopInfo sInfo;
static BOOL sCoop;                /* from the setup to the end of the battle */
static BOOL sAlone;               /* the owner fights alone: no offer */

/* What the battle brought. */
static struct {
    u32 money;
    u32 exp[PARTY_SIZE];
    u8  fought;                   /* bit per slot */
    u8  revived;                  /* 1 + the slot that got 1 HP back */
} sGain;

/* -------------------------------------------------------------- the battle */

BOOL pc_mp_coop_battle(void) {
    return sCoop;
}

BOOL pc_mp_coop_one_trainer(void) {
    return sCoop && (sInfo.trainer2 == 0 || sInfo.trainer2 == sInfo.trainer1);
}

BOOL pc_mp_coop_harmless(void) {
    return sInfo.harmless;
}

void pc_mp_coop_trainer_message(int trainerId, int battlerId, BOOL won, String *out) {
    int id = TRMSG_WIN;
    if (!won) {
        id = sInfo.trainer1 != sInfo.trainer2 ? TRMSG_LOSE : battlerId == BATTLER_ENEMY ? TRMSG_DBL_LOSE_1 : TRMSG_DBL_LOSE_2;
    }
    String_SetEmpty(out);
    if (TrainerMessageWithIdPairExists(trainerId, id, HEAP_ID_BATTLE)) {
        GetTrainerMessageByIdPair(trainerId, id, out, HEAP_ID_BATTLE);
    }
}

/* One trainer on two places: the Pokemon take turns, a single one is doubled. */
static void DealParty(Party *first, Party *second) {
    int count = Party_GetCount(first);
    for (int i = count - 1; i >= 0 && count > 1; i--) {
        Party_RemoveMon(i % 2 ? first : second, i);
    }
}

static BattleSetup *NewSetup(FieldSystem *fieldSystem) {
    static u8 sWholeParty[PARTY_SIZE];
    BattleSetup *setup = BattleSetup_New(HEAP_ID_FIELD2, COOP_BATTLE_TYPE);
    BattleSetup_InitForLinkBattle(setup, fieldSystem, sWholeParty);
    setup->battleBg = sInfo.battleBg;
    setup->terrain = sInfo.terrain;
    setup->timeOfDay = sInfo.timeOfDay;
    setup->weatherType = sInfo.weather;
    setup->mapSection = sInfo.mapSection;
    setup->mapNumber = sInfo.mapNumber;
    setup->trainerId[BATTLER_ENEMY] = sInfo.trainer1;
    setup->trainerId[BATTLER_ENEMY2] = pc_mp_coop_one_trainer() ? sInfo.trainer1 : sInfo.trainer2;
    EnemyTrainerSet_Init(setup, fieldSystem->saveData, HEAP_ID_FIELD2);
    setup->battleType = COOP_BATTLE_TYPE;
    if (pc_mp_coop_one_trainer()) {
        DealParty(setup->party[BATTLER_ENEMY], setup->party[BATTLER_ENEMY2]);
    }
    return setup;
}

static BOOL IsFighter(Pokemon *mon) {
    return GetMonData(mon, MON_DATA_SPECIES, NULL) != SPECIES_NONE && !GetMonData(mon, MON_DATA_IS_EGG, NULL);
}

/* As STATE_GET_EXP_START in battle_command.c. */
static u32 ExpFor(Pokemon *mon, u32 yield, PlayerProfile *profile) {
    if (GetItemAttr(GetMonData(mon, MON_DATA_HELD_ITEM, NULL), ITEM_VAR_HOLD_EFFECT, HEAP_ID_BATTLE) == HOLD_EFFECT_EXP_UP) {
        yield = yield * 150 / 100;
    }
    yield = yield * 150 / 100;   /* a trainer's */
    if (GetMonData(mon, MON_DATA_OT_ID, NULL) != PlayerProfile_GetTrainerID(profile)) {
        yield = yield * (GetMonData(mon, MON_DATA_LANGUAGE, NULL) != gGameLanguage ? 170 : 150) / 100;
    }
    return yield;
}

static void GainExp(Party *party, PlayerProfile *profile, Pokemon *enemy) {
    u32 species = GetMonData(enemy, MON_DATA_SPECIES, NULL);
    u32 yield = GetMonBaseStat(species, BASE_EXP_YIELD) * GetMonData(enemy, MON_DATA_LEVEL, NULL) / 7;
    int fighters = 0, sharers = 0;
    for (int i = 0; i < Party_GetCount(party); i++) {
        Pokemon *mon = Party_GetMonByIndex(party, i);
        if (IsFighter(mon) && GetMonData(mon, MON_DATA_HP, NULL) != 0) {
            fighters += sGain.fought >> i & 1;
            sharers += GetItemAttr(GetMonData(mon, MON_DATA_HELD_ITEM, NULL), ITEM_VAR_HOLD_EFFECT, HEAP_ID_BATTLE) == HOLD_EFFECT_EXP_SHARE;
        }
    }
    for (int i = 0; i < Party_GetCount(party); i++) {
        Pokemon *mon = Party_GetMonByIndex(party, i);
        BOOL fought = sGain.fought >> i & 1;
        u32 share = 0;
        if (!IsFighter(mon) || GetMonData(mon, MON_DATA_HP, NULL) == 0 || GetMonData(mon, MON_DATA_LEVEL, NULL) >= 100) {
            continue;
        }
        if (pc_exp_all()) {
            share = fought ? yield : yield / 2;
        } else {
            if (fought) {
                share = (sharers > 0 ? yield / 2 : yield) / fighters;
            }
            if (GetItemAttr(GetMonData(mon, MON_DATA_HELD_ITEM, NULL), ITEM_VAR_HOLD_EFFECT, HEAP_ID_BATTLE) == HOLD_EFFECT_EXP_SHARE) {
                share += yield / 2 / sharers;
            } else if (!fought) {
                continue;
            }
        }
        sGain.exp[i] += ExpFor(mon, share > 0 ? share : 1, profile);
        BattleScript_CalcEffortValues(party, i, species, GetMonData(enemy, MON_DATA_FORM, NULL));
    }
}

/* As BtlCmd_PayPrizeMoney; each player gets all of it. */
static u32 Prize(BattleSystem *battleSystem, Party *party) {
    u32 prize;
    battleSystem->ctx->prizeMoneyValue = 1;
    for (int i = 0; i < Party_GetCount(party); i++) {
        if (sGain.fought >> i & 1
            && GetItemAttr(GetMonData(Party_GetMonByIndex(party, i), MON_DATA_HELD_ITEM, NULL), ITEM_VAR_HOLD_EFFECT, HEAP_ID_BATTLE) == HOLD_EFFECT_MONEY_UP) {
            battleSystem->ctx->prizeMoneyValue = 2;
        }
    }
    prize = CalcPrizeMoney(battleSystem, battleSystem->ctx, BATTLER_ENEMY);   /* doubled: DOUBLES */
    if (!pc_mp_coop_one_trainer()) {
        prize = prize / 2 + CalcPrizeMoney(battleSystem, battleSystem->ctx, BATTLER_ENEMY2) / 2;
    } else if (sInfo.trainer2 == 0) {
        prize /= 2;
    }
    return prize;
}

/* Battle_BattleExit, while the battle's data and heap still exist. */
void pc_mp_coop_battle_over(BattleSystem *battleSystem) {
    SaveData *saveData = SaveData_Get();
    Party *party = SaveArray_Party_Get(saveData);
    PlayerProfile *profile = Save_PlayerData_GetProfile(saveData);
    int me = mp_link_aid() * 2;   /* our place: battler 0 or 2 */
    int outcome = battleSystem->battleOutcomeFlag & 0x3F;

    memset(&sGain, 0, sizeof sGain);
    if (outcome == BATTLE_OUTCOME_NONE) {
        return;                   /* somebody left: it never happened */
    }
    sGain.fought = battleSystem->monsBattled[me];
    for (int i = 0; i < Party_GetCount(party); i++) {
        static const int sKept[] = { MON_DATA_HP, MON_DATA_STATUS };
        Pokemon *from = Party_GetMonByIndex(battleSystem->trainerParty[me], i), *to = Party_GetMonByIndex(party, i);
        for (int k = 0; k < NELEMS(sKept); k++) {
            u32 value = GetMonData(from, sKept[k], NULL);
            SetMonData(to, sKept[k], &value);
        }
        for (int k = 0; k < MAX_MON_MOVES; k++) {
            u8 pp = GetMonData(from, MON_DATA_MOVE1_PP + k, NULL);
            if (GetMonData(from, MON_DATA_MOVE1 + k, NULL) == GetMonData(to, MON_DATA_MOVE1 + k, NULL)) {
                SetMonData(to, MON_DATA_MOVE1_PP + k, &pp);
            }
        }
    }
    for (int side = BATTLER_ENEMY; side <= BATTLER_ENEMY2; side += 2) {
        for (int i = 0; i < Party_GetCount(battleSystem->trainerParty[side]); i++) {
            if (battleSystem->monsBattled[side] >> i & 1) {
                Pokedex_SetMonSeenFlag(Save_Pokedex_Get(saveData), Party_GetMonByIndex(battleSystem->trainerParty[side], i));
            }
        }
    }
    if (outcome == BATTLE_OUTCOME_WIN) {
        sGain.money = Prize(battleSystem, party);
        for (int side = BATTLER_ENEMY; side <= BATTLER_ENEMY2; side += 2) {
            for (int i = 0; i < Party_GetCount(battleSystem->trainerParty[side]); i++) {
                GainExp(party, profile, Party_GetMonByIndex(battleSystem->trainerParty[side], i));
            }
        }
        PlayerProfile_AddMoney(profile, sGain.money);
        /* The friend finished it. The overworld needs somebody who can walk
         * behind the player: without one the game stops with "A communication
         * error has occurred", so this is done before it comes back. */
        for (int i = 0; i < Party_GetCount(party) && CountAlivePokemon(party) == 0; i++) {
            Pokemon *mon = Party_GetMonByIndex(party, i);
            if (IsFighter(mon)) {
                u32 value = 1;
                SetMonData(mon, MON_DATA_HP, &value);
                value = 0;
                SetMonData(mon, MON_DATA_STATUS, &value);
                sGain.revived = i + 1;
            }
        }
    }
    pc_log("mp: battle together over, outcome %d, money %u, exp %u %u %u %u %u %u, fought %02X", outcome, sGain.money,
        sGain.exp[0], sGain.exp[1], sGain.exp[2], sGain.exp[3], sGain.exp[4], sGain.exp[5], sGain.fought);
}

/* -------------------------------------------------------------- the reward */

enum {
    R_START, R_NEXT_MON, R_TOLD, R_LEVEL, R_LEARN, R_LEARNED, R_FULL, R_FULL_YESNO,
    R_FORGET, R_FORGET_APP, R_FORGET_FADE, R_FORGOTTEN,
    R_EVOLVE, R_EVOLVING, R_EVOLVED_FADE, R_FRIEND, R_LAST, R_END,
};

typedef struct {
    int step;
    BOOL friend;                  /* we joined somebody else's battle */
    int slot;                     /* the Pokemon being rewarded */
    BOOL toldRest;
    u8 rewarded, leveled;         /* bit per slot */
    int learnIndex;
    u16 move;
    BOOL left;                    /* the overworld was left for evolutions */
    PokemonSummaryArgs *summary;
    EvolutionTaskData *evolution;
} Reward;

static void InsertNames(Pokemon *mon, u16 move) {
    u16 name[POKEMON_NAME_LENGTH + 1];
    GetMonData(mon, MON_DATA_NICKNAME, name);
    Dialog_SetInsert(0, name);
    if (move != MOVE_NONE) {
        String *string = GetMoveName(move, HEAP_ID_FIELD1);
        Dialog_SetInsert(1, String_cstr(string));
        String_Delete(string);
    }
}

static BOOL sFanfare;

static BOOL Confirmed(void) {
    if (sFanfare) {
        sFanfare = IsFanfarePlaying();   /* must be asked every frame: it counts */
    }
    return !sFanfare && Dialog_Printed() && Dialog_Pressed(PAD_BUTTON_A | PAD_BUTTON_B);
}

/* First the Pokemon that fought, then the rest; -1 when all are done. */
static int NextRewarded(const Reward *r) {
    for (int fought = 1; fought >= 0; fought--) {
        for (int i = 0; i < PARTY_SIZE; i++) {
            if (sGain.exp[i] != 0 && !(r->rewarded >> i & 1) && (sGain.fought >> i & 1) == fought) {
                return i;
            }
        }
    }
    return -1;
}

static BOOL Task_Reward(TaskManager *taskManager) {
    FieldSystem *fieldSystem = TaskManager_GetFieldSystem(taskManager);
    Reward *r = TaskManager_GetEnvironment(taskManager);
    SaveData *saveData = fieldSystem->saveData;
    Party *party = SaveArray_Party_Get(saveData);
    Pokemon *mon = Party_GetMonByIndex(party, r->slot);
    int choice;

    switch (r->step) {
    case R_START:
        Dialog_Say(fieldSystem, "You got $%u for winning!", (unsigned)sGain.money);
        r->step = R_TOLD;
        break;
    case R_NEXT_MON:
        r->slot = NextRewarded(r);
        if (r->slot < 0) {
            r->slot = 0;
            r->step = R_EVOLVE;
            break;
        }
        r->rewarded |= 1 << r->slot;
        mon = Party_GetMonByIndex(party, r->slot);
        {
            u32 exp = GetMonData(mon, MON_DATA_EXPERIENCE, NULL) + sGain.exp[r->slot];   /* Pokemon_TryLevelUp stops at 100 */
            SetMonData(mon, MON_DATA_EXPERIENCE, &exp);
        }
        InsertNames(mon, MOVE_NONE);
        if (sGain.fought >> r->slot & 1 || !pc_exp_all()) {
            Dialog_Say(fieldSystem, DIALOG_INSERT_0 " gained\n%u Exp. Points!", (unsigned)sGain.exp[r->slot]);
            r->step = R_TOLD;
        } else if (!r->toldRest) {
            r->toldRest = TRUE;
            Dialog_Say(fieldSystem, "The rest of your team gained\nExp. Points too!");
            r->step = R_TOLD;
        } else {
            r->step = R_LEVEL;
        }
        break;
    case R_TOLD:
        if (Confirmed()) {
            r->step = r->rewarded == 0 ? R_NEXT_MON : R_LEVEL;
        }
        break;
    case R_LEVEL:
        if (!Pokemon_TryLevelUp(mon)) {
            r->step = R_NEXT_MON;
            break;
        }
        MonApplyFriendshipMod(mon, MON_MOOD_MODIFIER_LEVEL_UP_IN_BATTLE, MapHeader_GetMapSec(fieldSystem->location->mapId));
        ApplyMonMoodModifier(mon, 0);
        CalcMonStats(mon);
        r->leveled |= 1 << r->slot;
        r->learnIndex = 0;
        InsertNames(mon, MOVE_NONE);
        PlayFanfare(SEQ_ME_LVUP);
        sFanfare = TRUE;
        Dialog_Say(fieldSystem, DIALOG_INSERT_0 " grew to\nLv. %u!", (unsigned)GetMonData(mon, MON_DATA_LEVEL, NULL));
        r->step = R_LEARNED;
        break;
    case R_LEARNED:
        if (Confirmed()) {
            r->step = R_LEARN;
        }
        break;
    case R_LEARN: {
        u32 result = MonTryLearnMoveOnLevelUp(mon, &r->learnIndex, &r->move);
        if (result == 0) {
            r->step = R_LEVEL;
        } else if (result == MOVE_APPEND_FULL) {
            InsertNames(mon, r->move);
            Dialog_Say(fieldSystem, DIALOG_INSERT_0 " wants to learn " DIALOG_INSERT_1 ".\nForget another move for it?");
            r->step = R_FULL;
        } else if (result != MOVE_APPEND_KNOWN) {
            InsertNames(mon, r->move);
            Dialog_Say(fieldSystem, DIALOG_INSERT_0 " learned\n" DIALOG_INSERT_1 "!");
            r->step = R_LEARNED;
        }
        break;
    }
    case R_FULL:
        if (Dialog_Printed()) {
            Dialog_OpenYesNo(fieldSystem);
            r->step = R_FULL_YESNO;
        }
        break;
    case R_FULL_YESNO:
        choice = Dialog_MenuChoice();
        if (choice == 1) {
            Dialog_Close(fieldSystem);
            CallTask_LeaveOverworld(taskManager);
            r->step = R_FORGET;
        } else if (choice != LIST_NOTHING_CHOSEN) {
            Dialog_Say(fieldSystem, DIALOG_INSERT_0 " did not learn\n" DIALOG_INSERT_1 ".");
            r->step = R_LEARNED;
        }
        break;
    case R_FORGET:
        r->summary = LearnForgetMove_LaunchApp(HEAP_ID_FIELD3, fieldSystem, r->slot, r->move);
        r->step = R_FORGET_APP;
        break;
    case R_FORGET_APP:
        if (!FieldSystem_ApplicationIsRunning(fieldSystem)) {
            int moveSlot = MoveSelectionResult_GetMoveSlot((MoveSelectionResult *)r->summary);
            Heap_Free(r->summary);
            if (moveSlot < MAX_MON_MOVES) {
                PartyMonSetMoveInSlot(party, r->slot, moveSlot, r->move);
                r->move = MOVE_NONE;   /* learned */
            }
            CallTask_RestoreOverworld(taskManager);
            r->step = R_FORGET_FADE;
        }
        break;
    case R_FORGET_FADE:
        CallTask_FadeFromBlack(taskManager);
        r->step = R_FORGOTTEN;
        break;
    case R_FORGOTTEN:
        Dialog_Say(fieldSystem, r->move == MOVE_NONE ? "%sforgot a move and learned\n%s!" : "%sdid not learn\n%s.",
            DIALOG_INSERT_0 " ", DIALOG_INSERT_1);
        r->step = R_LEARNED;
        break;

    case R_EVOLVE:
        for (r->slot = 0; r->slot < PARTY_SIZE && !(r->leveled >> r->slot & 1); r->slot++) {
        }
        if (r->slot == PARTY_SIZE) {
            r->slot = 0;
            if (r->left) {
                CallTask_RestoreOverworld(taskManager);
                r->step = R_EVOLVED_FADE;
            } else {
                r->step = R_FRIEND;
            }
        } else {
            int method;
            mon = Party_GetMonByIndex(party, r->slot);
            u16 species = GetMonEvolution(party, mon, EVOCTX_LEVELUP, MapHeader_GetMapEvolutionMethod(fieldSystem->location->mapId), &method);
            if (species == SPECIES_NONE) {
                r->leveled &= ~(1 << r->slot);
            } else if (!r->left) {
                r->left = TRUE;
                Dialog_Close(fieldSystem);
                CallTask_LeaveOverworld(taskManager);
            } else {
                r->leveled &= ~(1 << r->slot);
                Heap_Create(HEAP_ID_3, HEAP_ID_EVOLUTION, 0x30000);
                r->evolution = EvolutionScene_New(party, mon, species, Save_PlayerData_GetOptionsAddr(saveData),
                    PokemonSummary_GetDefaultUnk2C(saveData), Save_Pokedex_Get(saveData), Save_Bag_Get(saveData),
                    Save_GameStats_Get(saveData), method, 3, HEAP_ID_EVOLUTION);
                r->step = R_EVOLVING;
            }
        }
        break;
    case R_EVOLVING:
        if (EvolutionScene_IsDone(r->evolution)) {
            EvolutionScene_Delete(r->evolution);
            Heap_Destroy(HEAP_ID_EVOLUTION);
            r->step = R_EVOLVE;
        }
        break;
    case R_EVOLVED_FADE:
        CallTask_FadeFromBlack(taskManager);
        r->step = R_FRIEND;
        break;

    case R_FRIEND:
        r->step = R_END;
        if (sGain.revived != 0) {
            InsertNames(Party_GetMonByIndex(party, sGain.revived - 1), MOVE_NONE);
            Dialog_Say(fieldSystem, DIALOG_INSERT_0 " got back up\nwith 1 HP.");
            r->step = R_LAST;
        }
        if (r->friend && sInfo.ordinary && !TrainerFlagCheck(saveData, sInfo.trainer1)) {
            TrainerFlagSet(saveData, sInfo.trainer1);
            if (!(sInfo.trainer2 == 0 || sInfo.trainer2 == sInfo.trainer1)) {
                TrainerFlagSet(saveData, sInfo.trainer2);
            }
            if (r->step == R_END) {
                Dialog_Say(fieldSystem, "This trainer now counts as beaten\nin your game too.");
                r->step = R_LAST;
            }
        }
        break;
    case R_LAST:
        if (Confirmed()) {
            r->step = R_END;
        }
        break;
    case R_END:
        Dialog_Close(fieldSystem);
        Heap_Free(r);
        return TRUE;
    }
    return FALSE;
}

static void CallTask_Reward(TaskManager *taskManager, BOOL friend) {
    Reward *r = Heap_AllocAtEnd(HEAP_ID_FIELD2, sizeof *r);
    memset(r, 0, sizeof *r);
    r->friend = friend;
    TaskManager_Call(taskManager, Task_Reward, r);
}

/* --------------------------------------------------------------- the friend */

typedef struct {
    int step;
    u32 winFlag;
} Join;

static BOOL Task_Join(TaskManager *taskManager) {
    FieldSystem *fieldSystem = TaskManager_GetFieldSystem(taskManager);
    Join *j = TaskManager_GetEnvironment(taskManager);
    int size;

    switch (j->step++) {
    case 0: {
        const void *extra = mp_link_extra(&size);
        memset(&sInfo, 0, sizeof sInfo);
        memcpy(&sInfo, extra, size < (int)sizeof sInfo ? size : (int)sizeof sInfo);
        sCoop = TRUE;
        pc_CallTask_CoopEncounter(taskManager, NewSetup(fieldSystem), &j->winFlag);
        break;
    }
    case 1:
        sCoop = FALSE;
        mp_link_disconnect(taskManager);
        break;
    case 2:
        if (j->winFlag == BATTLE_OUTCOME_WIN) {
            CallTask_Reward(taskManager, TRUE);
        } else if (j->winFlag == BATTLE_OUTCOME_NONE) {
            Dialog_Say(fieldSystem, "The connection was lost.");
        } else if (!sInfo.harmless) {
            CallTask_Blackout(taskManager);
        }
        break;
    case 3:
        if (Dialog_Printed() && !Dialog_Pressed(PAD_BUTTON_A | PAD_BUTTON_B) && j->winFlag == BATTLE_OUTCOME_NONE) {
            j->step--;
            break;
        } else if (!Dialog_Printed()) {
            j->step--;
            break;
        }
        Dialog_Close(fieldSystem);
        Heap_Free(j);
        return TRUE;
    }
    return FALSE;
}

void mp_coop_join(TaskManager *taskManager) {
    Join *j = Heap_AllocAtEnd(HEAP_ID_FIELD2, sizeof *j);
    memset(j, 0, sizeof *j);
    TaskManager_Call(taskManager, Task_Join, j);
}

/* ---------------------------------------------------------------- the owner */

enum {
    O_ASK, O_ASKED, O_YESNO, O_WAIT, O_LINK, O_BATTLE, O_UNLINK, O_REWARD, O_NOTE, O_ALONE, O_END,
};

typedef struct {
    int step;
    u32 trainer1, trainer2, a4, a5;
    enum HeapID heapID;
    u32 *winFlag;
    int friend;
    BOOL linked, ordinary;
} Owner;

/* The scripts all trainers share, not one written for this trainer. */
static BOOL IsOrdinaryTrainer(TaskManager *taskManager) {
    ScriptEnvironment *env = TaskManager_GetEnvironment(taskManager);
    if (env == NULL || env->check != Unk80_10_C_MAGIC) {
        return FALSE;
    }
    u16 script = env->activeScriptNumber;
    return script >= _std_npc_trainer && script < _std_npc_trainer_2 + (_std_npc_trainer_2 - _std_npc_trainer);
}

static void FillInfo(FieldSystem *fieldSystem, const Owner *o) {
    BattleSetup *setup = BattleSetup_New(HEAP_ID_FIELD2, BATTLE_TYPE_TRAINER);
    BattleSetup_InitFromFieldSystem(setup, fieldSystem);
    memset(&sInfo, 0, sizeof sInfo);
    sInfo.trainer1 = o->trainer1;
    sInfo.trainer2 = o->trainer2;
    sInfo.mapSection = setup->mapSection;
    sInfo.mapNumber = setup->mapNumber;
    sInfo.battleBg = setup->battleBg;
    sInfo.terrain = setup->terrain;
    sInfo.timeOfDay = setup->timeOfDay;
    sInfo.weather = setup->weatherType;
    sInfo.ordinary = o->ordinary;
    sInfo.harmless = o->a4 != 0;
    BattleSetup_Delete(setup);
}

static BOOL Task_Owner(TaskManager *taskManager) {
    FieldSystem *fieldSystem = TaskManager_GetFieldSystem(taskManager);
    Owner *o = TaskManager_GetEnvironment(taskManager);
    BOOL open;
    u8 yes;
    int choice;

    switch (o->step) {
    case O_ASK:
        Dialog_Say(fieldSystem, "Wait for a friend to fight\nthis trainer together?");
        o->step = O_ASKED;
        break;
    case O_ASKED:
        if (Dialog_Printed()) {
            Dialog_OpenYesNo(fieldSystem);
            o->step = O_YESNO;
        }
        break;
    case O_YESNO:
        choice = Dialog_MenuChoice();
        if (choice == 1 && mp_link_online() != 0) {
            FillInfo(fieldSystem, o);
            mp_link_ask(mp_link_online(), MP_COOP, &sInfo, sizeof sInfo);
            Dialog_Say(fieldSystem, "Waiting for player...\nPress B to fight alone.");
            o->step = O_WAIT;
        } else if (choice != LIST_NOTHING_CHOSEN) {
            o->step = O_ALONE;
        }
        break;
    case O_WAIT:
        yes = mp_link_answers(&open);
        if (yes != 0) {
            u8 players[2];
            for (o->friend = 0; !(yes >> o->friend & 1); o->friend++) {
            }
            players[0] = mp_link_me();
            players[1] = o->friend;
            mp_link_start(players, 2, &sInfo, sizeof sInfo);
            Dialog_Say(fieldSystem, "%s joins you!", mp_link_name(o->friend));
            mp_link_connect(taskManager, &o->linked);
            o->step = O_LINK;
        } else if (!open) {
            mp_link_cancel();
            Dialog_Say(fieldSystem, "Nobody can come now.\nYou fight alone!");
            o->step = O_NOTE;
        } else if (Dialog_Pressed(PAD_BUTTON_B)) {
            mp_link_cancel();
            o->step = O_ALONE;
        }
        break;
    case O_LINK:
        if (!o->linked) {
            mp_link_disconnect(taskManager);
            Dialog_Say(fieldSystem, "The connection was lost.\nYou fight alone!");
            o->step = O_NOTE;
            break;
        }
        Dialog_Close(fieldSystem);
        sCoop = TRUE;
        GameStats_Inc(Save_GameStats_Get(fieldSystem->saveData), GAME_STAT_TRAINER_BATTLES);
        pc_CallTask_CoopEncounter(taskManager, NewSetup(fieldSystem), o->winFlag);
        o->step = O_BATTLE;
        break;
    case O_BATTLE:
        sCoop = FALSE;
        mp_link_disconnect(taskManager);
        o->step = O_UNLINK;
        break;
    case O_UNLINK:
        if (*o->winFlag == BATTLE_OUTCOME_WIN) {
            CallTask_Reward(taskManager, FALSE);
            o->step = O_END;
        } else if (*o->winFlag == BATTLE_OUTCOME_NONE) {
            Dialog_Say(fieldSystem, "%s is gone.\nYou fight alone!", mp_link_name(o->friend));
            o->step = O_NOTE;
        } else {
            o->step = O_END;   /* the script knows what to do */
        }
        break;

    case O_NOTE:
        if (Dialog_Printed() && Dialog_Pressed(PAD_BUTTON_A | PAD_BUTTON_B)) {
            o->step = O_ALONE;
        }
        break;
    case O_ALONE:
        Dialog_Close(fieldSystem);
        sAlone = TRUE;
        SetupAndStartTrainerBattle(taskManager, o->trainer1, o->trainer2, 0, o->a4, o->a5, o->heapID, o->winFlag);
        sAlone = FALSE;
        o->step = O_END;
        break;
    case O_END:
        Dialog_Close(fieldSystem);
        Heap_Free(o);
        return TRUE;
    }
    return FALSE;
}

BOOL pc_mp_coop_offer(TaskManager *taskManager, u32 trainer1, u32 trainer2, u32 followerTrainer, u32 a4, u32 a5, enum HeapID heapID, u32 *winFlag) {
    FieldSystem *fieldSystem = TaskManager_GetFieldSystem(taskManager);
    if (sAlone || mp_link_online() == 0 || followerTrainer != 0 || winFlag == NULL
        || CountAlivePokemon(SaveArray_Party_Get(fieldSystem->saveData)) == 0) {
        return FALSE;
    }
    Owner *o = Heap_AllocAtEnd(HEAP_ID_FIELD2, sizeof *o);
    memset(o, 0, sizeof *o);
    o->trainer1 = trainer1;
    o->trainer2 = trainer2;
    o->a4 = a4;
    o->a5 = a5;
    o->heapID = heapID;
    o->winFlag = winFlag;
    o->ordinary = IsOrdinaryTrainer(taskManager);
    TaskManager_Call(taskManager, Task_Owner, o);
    return TRUE;
}
