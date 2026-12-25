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

#endif /* PHG_MP_LINK_H */
