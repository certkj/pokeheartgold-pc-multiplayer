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
#include <stdint.h>

#define MP_CLIENT_PLAYERS 4   /* = MP_MAX_PLAYERS (mp_common.h, checked in mp_client.c) */

typedef enum { MP_OFFLINE, MP_CONNECTING, MP_ONLINE } MpState;

typedef struct {
    bool online;
    char name[17];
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
/* The version the players must share, e.g. "HeartGold-1a2b3c4d5e6f". */
const char *mp_client_version(void);

#endif /* PHG_MP_CLIENT_H */
