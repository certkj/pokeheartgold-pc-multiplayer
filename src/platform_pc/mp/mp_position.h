/* mp_position.h - where a player stands in the overworld and what they look
 * like, as sent to the other players (MP_MSG_POSITION, mp_common.h). */
#ifndef PHG_MP_POSITION_H
#define PHG_MP_POSITION_H

#include <stdint.h>

#define MP_NOWHERE 0xFFFFu   /* MpPosition.map: not in the overworld (title screen) */

typedef struct {
    uint16_t map;        /* map id, or MP_NOWHERE (then the rest is unused) */
    uint16_t x, z;       /* tile; outdoor maps share one coordinate space */
    int32_t  y;          /* height, fx32 */
    uint8_t  dir;        /* DIR_NORTH.. */
    uint8_t  move;       /* movement command that led to this tile: speed, jump... */
    uint8_t  gender;     /* 0 boy, 1 girl */
    uint8_t  state;      /* PLAYER_STATE_* (walking, cycling, surfing...) */
    uint16_t monSpecies; /* the following Pokemon, 0 = none to be seen */
    uint8_t  monForm;
    uint8_t  monGender;
    uint8_t  monShiny;
    uint16_t monX, monZ; /* its tile */
} MpPosition;

#endif /* PHG_MP_POSITION_H */
