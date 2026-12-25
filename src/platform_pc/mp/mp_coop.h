/*
 * mp_coop.h - a trainer battle fought by two players.
 *
 * The one who meets the trainer (the owner) is asked whether to wait for a
 * friend; whoever accepts joins from wherever they are. The battle is the
 * Battle Tower's link multi battle, with the real trainers: each player has
 * one Pokemon out, and so has each trainer; a trainer alone uses both places,
 * with the Pokemon dealt between them.
 */
#ifndef PHG_MP_COOP_H
#define PHG_MP_COOP_H

#include "field_types_def.h"
#include "heap.h"
#include "task.h"

struct BattleSystem;
struct String;
struct BattleSetup;

/* SetupAndStartTrainerBattle: TRUE when the battle is taken care of here. */
BOOL pc_mp_coop_offer(TaskManager *taskManager, u32 trainer1, u32 trainer2, u32 followerTrainer, u32 a4, u32 a5, enum HeapID heapID, u32 *winFlag);
/* Both players choose their team of three and wait for each other. */
void mp_coop_prepare(TaskManager *taskManager);
/* The party menu is open for that: fainted Pokemon cannot be chosen. */
BOOL pc_mp_coop_choosing(void);
/* The invited player's part, once the games are linked. */
void mp_coop_join(TaskManager *taskManager);

/* The battle running is one of these... */
BOOL pc_mp_coop_battle(void);
/* ...against one trainer on both places. */
BOOL pc_mp_coop_one_trainer(void);
/* Battle_BattleExit: keeps what the battle brings to our player. */
void pc_mp_coop_battle_over(struct BattleSystem *battleSystem);

/* What the trainer says when beaten, or when they win. */
void pc_mp_coop_trainer_message(int trainerId, int battlerId, BOOL won, struct String *out);
/* blackout.c: what the loss has cost. */
struct String *pc_mp_coop_loss_text(enum HeapID heapID);
/* Losing is part of the story: the script goes on. */
BOOL pc_mp_coop_harmless(void);

/* The bag, see mp_coop_bag.c. */
struct BattleContext;
struct PcItemInfo;
/* What the player's game must know to tell whether an item works. */
void pc_mp_coop_item_info(struct BattleContext *ctx, int battlerId, struct PcItemInfo *info);
void pc_mp_coop_item_info_received(struct BattleSystem *battleSystem, int battlerId, int slot, const struct PcItemInfo *info);
/* Would it do anything? Changes nothing. */
BOOL pc_mp_coop_item_works(struct BattleSystem *battleSystem, int battlerId, int slot, int move, int item);
/* The item is used: writes the battle script, whose own commands (from 225)
 * pc_mp_coop_script runs. */
void pc_mp_coop_item_input(struct BattleSystem *battleSystem, struct BattleContext *ctx);
BOOL pc_mp_coop_script(struct BattleSystem *battleSystem, struct BattleContext *ctx);
void pc_mp_coop_party_mon_received(struct BattleSystem *battleSystem, int battlerId, const void *data);

/* encounter.c: the battle itself, back to the overworld unless it is lost. */
void pc_CallTask_CoopEncounter(TaskManager *taskManager, struct BattleSetup *setup, u32 *winFlag);

#endif /* PHG_MP_COOP_H */
