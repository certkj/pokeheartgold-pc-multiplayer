/*
 * mp_client.h - the game's connection to a multiplayer server.
 *
 * The connection lives in its own thread, so that neither a slow network nor a
 * paused game (window being dragged, loading) disturbs the other. The game
 * side only calls the functions below, from its own thread, and learns what
 * happened through mp_client_poll().
 */
#ifndef PHG_MP_CLIENT_H
#define PHG_MP_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mp_position.h"

#define MP_CLIENT_PLAYERS 4   /* = MP_MAX_PLAYERS (mp_common.h, checked in mp_client.c) */

typedef enum { MP_OFFLINE, MP_CONNECTING, MP_ONLINE } MpState;

typedef struct {
    bool     online;
    uint32_t serial;         /* changes when the id is given to another player */
    char     name[17];
} MpPlayer;

typedef enum {
    MP_EVENT_CONNECTED,      /* text: our name (the server may have changed it) */
    MP_EVENT_JOINED,         /* another player; text: name */
    MP_EVENT_LEFT,           /* another player; text: name */
    MP_EVENT_DISCONNECTED,   /* or could not connect; text: why, for the player */
} MpEventType;

typedef struct {
    MpEventType type;
    uint8_t     id;          /* JOINED, LEFT: player id; CONNECTED: ours */
    char        text[160];
} MpEvent;

/* Starts connecting; false while the previous connection is still closing. */
bool        mp_client_connect(const char *address, const char *password, const char *name);
void        mp_client_disconnect(void);
MpState     mp_client_state(void);
/* Next event, oldest first; false when there is none. */
bool        mp_client_poll(MpEvent *ev);
/* Copies who is online, indexed by player id; returns our own id. */
int         mp_client_players(MpPlayer out[MP_CLIENT_PLAYERS]);

/* Our position, sent in order. wants_position: nobody has a valid one of us
 * yet (just connected, or back from the title screen). field_running: the
 * overworld is loaded, even behind a menu or a battle; when it no longer says
 * so for a moment, the others are told that we are nowhere. */
bool        mp_client_wants_position(void);
void        mp_client_send_position(const MpPosition *p);
void        mp_client_field_running(void);
void        mp_client_check_field(void);
/* The next position heard from player `id`, oldest first; false if none. */
bool        mp_client_next_position(int id, MpPosition *out);
/* The latest one, taken already or not (the game forgets it in a soft reset). */
bool        mp_client_last_position(int id, MpPosition *out);

/* Messages from game to game (mp_link.h), to the players whose bits are set in
 * `targets`: delivered in order. next_link gives the size, -1 when none waits. */
#define MP_CLIENT_LINK_MAX 512   /* = MP_LINK_MAX */
bool        mp_client_send_link(uint8_t targets, const void *data, size_t size);
int         mp_client_next_link(int *from, uint8_t out[MP_CLIENT_LINK_MAX]);

/* The version the players must share, e.g. "HeartGold-1a2b3c4d5e6f". */
const char *mp_client_version(void);

#endif /* PHG_MP_CLIENT_H */
