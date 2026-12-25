/*
 * mp_link.h - playing together (game side): trades, battles between players
 * and trainer battles fought by two players.
 *
 * Two to four games form a session. The game's own wireless code then links
 * them as if they stood in a Pokemon Center; its radio (nitro/wm_pc.c) goes
 * through the multiplayer server.
 */
#ifndef PHG_MP_LINK_H
#define PHG_MP_LINK_H

#include "field_types_def.h"
#include "task.h"

/* Once per frame while the overworld exists, even behind a battle. */
void pc_mp_link_update(FieldSystem *fieldSystem);

/* A battle between players or with a friend is running (or being prepared). */
BOOL pc_mp_link_active(void);
/* Another player of the session is gone: the battle cannot go on. */
BOOL pc_mp_link_lost(void);

/* ------------------------------------------------------------ for mp_coop.c */

typedef enum {
    MP_TRADE,
    MP_SINGLE,
    MP_DOUBLE,
    MP_MULTI,      /* four players, 2 on 2; extra: the inviter's partner */
    MP_COOP,       /* two players against a trainer; extra: CoopInfo (mp_coop.c) */
    MP_ACTIVITY_COUNT,
} MpActivity;
#define MP_MAX_EXTRA 128

int         mp_link_me(void);              /* our player id */
u8          mp_link_online(void);          /* the other players: bit per id */
const char *mp_link_name(int player);
/* Invites these players; who leaves counts as a no. */
void        mp_link_ask(u8 players, MpActivity activity, const void *extra, int size);
/* Those who said yes; *open: somebody has not answered. */
u8          mp_link_answers(BOOL *open);
void        mp_link_cancel(void);
/* Starts with those who said yes: players in the order of their AIDs, us
 * first. The others are told not to wait. */
void        mp_link_start(const u8 *players, int count, const void *extra, int size);
/* In a session, before the games are linked: ready when all have said so. */
void        mp_link_ready(void);
BOOL        mp_link_all_ready(void);
int         mp_link_aid(void);             /* ours in the session */
const void *mp_link_extra(int *size);      /* of the session */
/* Tasks: links the games with the game's own wireless code, and ends it. */
void        mp_link_connect(TaskManager *taskManager, BOOL *ok);
void        mp_link_disconnect(TaskManager *taskManager);

#endif /* PHG_MP_LINK_H */
