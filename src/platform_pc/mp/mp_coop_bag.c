/*
 * mp_coop_bag.c - the bag in a trainer battle fought by two players.
 *
 * In the game an item works at the moment it is chosen, on the player's own
 * screen, which only fits a battle that runs in one game. Here choosing only
 * checks whether the item would work and takes it out of the bag; it is used
 * in the turn, by the game that runs the battle, and both games show it.
 */
#include "global.h"

#include "constants/battle.h"
#include "constants/battle_subscript.h"
#include "constants/items.h"
#include "constants/message_tags.h"
#include "constants/sndseq.h"

#include "battle/battle.h"
#include "battle/battle_controller.h"
#include "battle/battle_controller_opponent.h"
#include "battle/battle_controller_packets.h"
#include "battle/battle_controller_player.h"
#include "battle/battle_system.h"
#include "msgdata/msg/msg_0197.h"

#include "communication_core.h"
#include "heap.h"
#include "item.h"
#include "pokemon.h"

#include "mp_coop.h"
#include "platform_pc.h"

#include <string.h>

/* Battle script commands, as in asm/macros/btlcmd.inc; the game has 225, the
 * last of them End. */
enum {
    CMD_WAIT = 14,
    CMD_UPDATE_HP_VALUE = 26,
    CMD_UPDATE_HP_BAR = 27,
    CMD_WAIT_BUTTON = 30,
    CMD_PLAY_SOUND = 31,
    CMD_BAR_STATUS = 66,
    CMD_ANIMATION = 69,
    CMD_END = 224,
    CMD_PC_USED = 225,            /* "... used one ...!" */
    CMD_PC_APPLY = 226,           /* the item works */
    CMD_PC_RESULT = 227,          /* what it did; more commands may follow */
};

static struct {
    int battler, slot, move;
    u16 item;
    u8  pocket;
    BattleMessage result;
} sUse;

/* ------------------------------------------------------- choosing the item */

void pc_mp_coop_item_info(BattleContext *ctx, int battlerId, PcItemInfo *info) {
    const BattleMon *mon = &ctx->battleMons[battlerId];
    info->status = mon->status;
    info->status2 = mon->status2;
    memcpy(info->statChanges, mon->statChanges, sizeof info->statChanges);
    info->mistTurns = ctx->fieldSideConditionData[0].mistTurns;
}

/* The game that does not run the battle has no idea of these. */
void pc_mp_coop_item_info_received(BattleSystem *battleSystem, int battlerId, int slot, const PcItemInfo *info) {
    BattleContext *ctx = battleSystem->ctx;
    BattleMon *mon = &ctx->battleMons[battlerId];
    if (Comm_GetLocalNetId() == 0) {
        return;
    }
    ctx->selectedMonIndex[battlerId] = slot;
    mon->status = info->status;
    mon->status2 = info->status2;
    memcpy(mon->statChanges, info->statChanges, sizeof info->statChanges);
    ctx->fieldSideConditionData[0].mistTurns = info->mistTurns;
}

BOOL pc_mp_coop_item_works(BattleSystem *battleSystem, int battlerId, int slot, int move, int item) {
    BattleContext *ctx = battleSystem->ctx;
    Pokemon *mon = BattleSystem_GetPartyMon(battleSystem, battlerId, slot);
    Pokemon *savedMon = AllocMonZeroed(HEAP_ID_BATTLE);
    BattleMon savedBattleMon = ctx->battleMons[battlerId];
    u32 savedFlags = ctx->fieldSideConditionFlags[0];
    SideConditionData savedSide = ctx->fieldSideConditionData[0];
    BOOL works;

    CopyPokemonToPokemon(mon, savedMon);
    works = BattleSystem_RecoverStatus(battleSystem, battlerId, slot, move, item);
    CopyPokemonToPokemon(savedMon, mon);
    Heap_Free(savedMon);
    ctx->battleMons[battlerId] = savedBattleMon;
    ctx->fieldSideConditionFlags[0] = savedFlags;
    ctx->fieldSideConditionData[0] = savedSide;
    return works;
}

/* ------------------------------------------------------------ using the item */

/* The Pokemon after the item, for the party every game keeps. */
typedef struct {
    u8  command, slot;
    u16 hp;
    u32 status;
    u8  pp[MAX_MON_MOVES];
    u8  friendship;
} PartyMonPacket;

static void SendPartyMon(BattleSystem *battleSystem, int battlerId, int slot) {
    Pokemon *mon = BattleSystem_GetPartyMon(battleSystem, battlerId, slot);
    PartyMonPacket packet;
    memset(&packet, 0, sizeof packet);
    packet.command = OPPONENT_COMMAND_PC_PARTY_MON;
    packet.slot = slot;
    packet.hp = GetMonData(mon, MON_DATA_HP, NULL);
    packet.status = GetMonData(mon, MON_DATA_STATUS, NULL);
    for (int i = 0; i < MAX_MON_MOVES; i++) {
        packet.pp[i] = GetMonData(mon, MON_DATA_MOVE1_PP + i, NULL);
    }
    packet.friendship = GetMonData(mon, MON_DATA_FRIENDSHIP, NULL);
    BattleController_EmitPacket(battleSystem, BATTLE_PACKET_COMMAND, battlerId, &packet, sizeof packet);
}

void pc_mp_coop_party_mon_received(BattleSystem *battleSystem, int battlerId, const void *data) {
    const PartyMonPacket *packet = data;
    Pokemon *mon = BattleSystem_GetPartyMon(battleSystem, battlerId, packet->slot);
    u32 hp = packet->hp, status = packet->status;
    u8 friendship = packet->friendship;
    SetMonData(mon, MON_DATA_HP, &hp);
    SetMonData(mon, MON_DATA_STATUS, &status);
    SetMonData(mon, MON_DATA_FRIENDSHIP, &friendship);
    for (int i = 0; i < MAX_MON_MOVES; i++) {
        u8 pp = packet->pp[i];
        SetMonData(mon, MON_DATA_MOVE1_PP + i, &pp);
    }
}

static void SetResult(u16 id, u8 tag, int param1) {
    memset(&sUse.result, 0, sizeof sUse.result);
    sUse.result.id = id;
    sUse.result.tag = tag;
    sUse.result.param[0] = sUse.battler | sUse.slot << 8;
    sUse.result.param[1] = param1;
}

static void CureMessage(void) {
    static const struct { u16 attribute, message; } sCures[] = {
        { ITEMATTR_SLP_HEAL, msg_0197_01210 }, { ITEMATTR_PSN_HEAL, msg_0197_01207 }, { ITEMATTR_BRN_HEAL, msg_0197_01209 },
        { ITEMATTR_FRZ_HEAL, msg_0197_01211 }, { ITEMATTR_PRZ_HEAL, msg_0197_01208 }, { ITEMATTR_CFS_HEAL, msg_0197_01212 },
        { ITEMATTR_INF_HEAL, msg_0197_01213 },
    };
    int count = 0, message = 0;
    for (int i = 0; i < NELEMS(sCures); i++) {
        if (GetItemAttr(sUse.item, sCures[i].attribute, HEAP_ID_BATTLE)) {
            message = sCures[i].message;
            count++;
        }
    }
    SetResult(count == 1 ? message : msg_0197_01229, TAG_NICKNAME, 0);
}

static void BoostMessage(void) {
    static const struct { u16 item; u8 stat; } sBoosts[] = {
        { ITEM_X_ATTACK, STAT_ATK }, { ITEM_X_DEFENSE, STAT_DEF }, { ITEM_X_SPEED, STAT_SPEED }, { ITEM_X_ACCURACY, STAT_ACC },
        { ITEM_X_SPECIAL, STAT_SPATK }, { ITEM_X_SP__DEF, STAT_SPDEF },
    };
    if (sUse.item == ITEM_GUARD_SPEC_) {
        SetResult(msg_0197_01204, TAG_NONE, 0);
    } else if (sUse.item == ITEM_DIRE_HIT) {
        SetResult(msg_0197_01205, TAG_NICKNAME, 0);
    } else {
        for (int i = 0; i < NELEMS(sBoosts); i++) {
            if (sBoosts[i].item == sUse.item) {
                SetResult(msg_0197_01203, TAG_NICKNAME_STAT, sBoosts[i].stat);
            }
        }
    }
}

/* Lets the item work, tells both games and writes what they show next. */
static void Apply(BattleSystem *battleSystem, BattleContext *ctx) {
    int *script = ctx->battleScriptBuffer + ctx->scriptSeqNo, n = 0;
    BattleMon *battleMon = &ctx->battleMons[sUse.battler];
    BOOL active = sUse.slot == ctx->selectedMonIndex[sUse.battler] && battleMon->hp != 0;
    Pokemon *mon;
    int hp, battleHp = battleMon->hp, healed;

    if (sUse.pocket == BTLPOCKETLIST_BALLS) {
        SetResult(msg_0197_00859, TAG_NONE, 0);
    } else {
        if (sUse.pocket == BTLPOCKETLIST_BATTLE_ITEMS) {
            sUse.slot = ctx->selectedMonIndex[sUse.battler];
        }
        mon = BattleSystem_GetPartyMon(battleSystem, sUse.battler, sUse.slot);
        hp = GetMonData(mon, MON_DATA_HP, NULL);
        if (!BattleSystem_RecoverStatus(battleSystem, sUse.battler, sUse.slot, sUse.move, sUse.item)) {
            SetResult(msg_0197_00607, TAG_NONE, 0);
        } else {
            healed = GetMonData(mon, MON_DATA_HP, NULL) - hp;
            SendPartyMon(battleSystem, sUse.battler, sUse.slot);
            script[n++] = CMD_WAIT;
            if (sUse.pocket == BTLPOCKETLIST_BATTLE_ITEMS) {
                script[n++] = CMD_ANIMATION;
                script[n++] = BATTLER_CATEGORY_ATTACKER;
                script[n++] = BATTLE_ANIMATION_STAT_BOOST;
                script[n++] = CMD_WAIT;
                BoostMessage();
            } else if (active) {
                script[n++] = CMD_ANIMATION;
                script[n++] = BATTLER_CATEGORY_ATTACKER;
                script[n++] = BATTLE_ANIMATION_RESTORE_HP;
                script[n++] = CMD_WAIT;
                script[n++] = CMD_BAR_STATUS;
                script[n++] = BATTLER_CATEGORY_ATTACKER;
                script[n++] = BATTLE_ANIMATION_NONE;
                script[n++] = CMD_WAIT;
            }
            if (healed > 0) {
                SetResult(msg_0197_01214, TAG_NICKNAME_NUM, healed);
                if (active) {
                    battleMon->hp = battleHp;      /* the bar fills now */
                    ctx->hpCalc = healed;
                    script[n++] = CMD_UPDATE_HP_BAR;
                    script[n++] = BATTLER_CATEGORY_ATTACKER;
                    script[n++] = CMD_WAIT;
                    script[n++] = CMD_UPDATE_HP_VALUE;
                    script[n++] = BATTLER_CATEGORY_ATTACKER;
                }
            } else if (GetItemAttr(sUse.item, ITEMATTR_PP_RESTORE, HEAP_ID_BATTLE)
                || GetItemAttr(sUse.item, ITEMATTR_PP_RESTORE_ALL, HEAP_ID_BATTLE)) {
                memset(&sUse.result, 0, sizeof sUse.result);   /* nothing to say */
            } else if (sUse.pocket != BTLPOCKETLIST_BATTLE_ITEMS) {
                CureMessage();
            }
        }
    }
    if (sUse.result.id != 0) {
        script[n++] = CMD_PC_RESULT;
        script[n++] = CMD_WAIT;
        script[n++] = CMD_WAIT_BUTTON;
        script[n++] = 30;
    }
    script[n++] = CMD_END;
}

void pc_mp_coop_item_input(BattleSystem *battleSystem, BattleContext *ctx) {
    static const int sScript[] = {
        CMD_WAIT_BUTTON, 15,
        CMD_PLAY_SOUND, BATTLER_CATEGORY_ATTACKER, SEQ_SE_DP_KAIFUKU,
        CMD_PC_USED,
        CMD_WAIT,
        CMD_WAIT_BUTTON, 30,
        CMD_PC_APPLY,             /* writes the rest */
    };
    const BattleItem *item = (const BattleItem *)&ctx->playerActions[ctx->battlerIdAttacker].commandParam;

    memset(&sUse, 0, sizeof sUse);
    sUse.battler = ctx->battlerIdAttacker;
    sUse.item = item->id;
    sUse.pocket = item->page & 0xF;
    sUse.move = item->page >> 4;
    sUse.slot = sUse.pocket <= BTLPOCKETLIST_STATUS_RESTORE ? item->monIndex - 1 : 0;
    pc_log("mp: player %d uses item %d on Pokemon %d", sUse.battler / 2, sUse.item, sUse.slot);
    memcpy(ctx->battleScriptBuffer, sScript, sizeof sScript);
    ctx->scriptSeqNo = 0;
}

BOOL pc_mp_coop_script(BattleSystem *battleSystem, BattleContext *ctx) {
    BattleMessage message;
    switch (ctx->battleScriptBuffer[ctx->scriptSeqNo++]) {
    case CMD_PC_USED:
        memset(&message, 0, sizeof message);
        message.id = msg_0197_00857;
        message.tag = TAG_TRNAME_ITEM;
        message.param[0] = sUse.battler;
        message.param[1] = sUse.item;
        BattleController_EmitPrintMessage(battleSystem, ctx, &message);
        break;
    case CMD_PC_APPLY:
        Apply(battleSystem, ctx);
        break;
    case CMD_PC_RESULT:
        message = sUse.result;
        BattleController_EmitPrintMessage(battleSystem, ctx, &message);
        break;
    }
    return FALSE;
}
