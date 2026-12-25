/*
 * mp_field.h - the other players in the overworld (game side).
 *
 * Each one is a map object, and so is the Pokemon that follows them. Those
 * objects are only a picture: MapObject_IsRemotePlayer tells the game to let
 * everybody walk through them, never to talk to them and never to save them.
 */
#ifndef PHG_MP_FIELD_H
#define PHG_MP_FIELD_H

#include "field_types_def.h"

/* Once per frame while the overworld exists, even behind a menu or a battle
 * (FieldSystem_Main). */
void pc_mp_field_update(FieldSystem *fieldSystem);

/* The other player our player faces (or stands on), -1 if none. */
int pc_mp_field_facing(FieldSystem *fieldSystem);

#endif /* PHG_MP_FIELD_H */
